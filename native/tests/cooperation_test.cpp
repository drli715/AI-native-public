#include "cooperation.hpp"
#include "lifecycle_fixture.hpp"
#include "memory.hpp"
#include <atomic>
#include <chrono>
#include <future>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>
using namespace native_agent_c;
namespace {
unsigned checks=0;
void require(bool b,const char* text){++checks;if(!b)throw std::runtime_error(text);}
template<class T> T sized(){T t{};t.struct_size=sizeof(t);return t;}
#ifdef NA_TEST_COOPERATION
struct Fixture {
    Runtime rt{32};Lifecycle life{rt};na_handle host=0,session=0;std::vector<na_handle> a;
    Fixture(){auto h=lifecycle_config();h.entity_count=16;for(unsigned i=0;i<16;++i)h.entities[i]={101+i,1+i};host=life.attach(h);session=life.session(host,{sizeof(na_session_config),2,15,0,7});for(unsigned i=0;i<6;++i)a.push_back(life.bind(session,{sizeof(na_agent_binding),i==5?1u:3u,101+i,1+i}));Cooperation::open(rt.handle(),host,{sizeof(na_coop_config),2,2,8,60000000000ULL});}
    na_handle bind(unsigned i,unsigned permissions=3,std::uint64_t team=7){auto s=life.session(host,{sizeof(na_session_config),2,15,0,team});return life.bind(s,{sizeof(na_agent_binding),permissions,101+i,1+i});}
};
na_coop_claim_request request(std::uint64_t id,std::uint64_t key=1,std::uint64_t expected=0,unsigned kind=1,std::uint64_t ttl=60000000000ULL){return {sizeof(na_coop_claim_request),kind,key,id,expected,ttl};}
void messages(){
    Fixture f;auto rt=f.rt.handle();auto q=sized<na_coop_message_request>();q.channel=1;q.message_id=1;q.ttl_ns=20000000;q.data_size=1;q.data[0]=42;q.target=f.a[1];auto m=Cooperation::send(rt,f.a[0],q);auto out=sized<na_coop_message>();auto r=na_coop_receive_query{sizeof(na_coop_receive_query),1,0};
    require(Cooperation::receive(rt,f.a[1],r).data[0]==42,"direct message received");
    require(na_coop_receive(rt,f.a[2],&r,&out)==NA_NOT_FOUND,"direct target filtering");
    require(Cooperation::send(rt,f.a[0],q).sequence==m.sequence,"send retry preserves sequence and expiry");q.data[0]=9;require(na_coop_send(rt,f.a[0],&q,&out)==NA_CONFLICT,"same message id different data rejected");q.data[0]=42;q.message_id=2;q.target=0;Cooperation::send(rt,f.a[0],q);
    require(Cooperation::receive(rt,f.a[2],r).message_id==2,"broadcast visible");q.message_id=3;require(na_coop_send(rt,f.a[0],&q,&out)==NA_BACKPRESSURE,"bounded message backpressure");
    q.message_id=1;require(na_coop_send(rt,f.a[0],&q,&out)==NA_CONFLICT,"out of order message rejected");
    const auto other=f.bind(6,3,8),privileged=f.bind(7,15),no_team=f.bind(8,1),zero=f.bind(9,3,0);
    require(na_coop_receive(rt,other,&r,&out)==NA_NOT_FOUND&&na_coop_receive(rt,privileged,&r,&out)==NA_NOT_FOUND,"team and permission isolation");
    q.message_id=3;q.target=other;require(na_coop_send(rt,f.a[0],&q,&out)==NA_PERMISSION_DENIED,"cannot target another team");
    require(na_coop_receive(rt,no_team,&r,&out)==NA_PERMISSION_DENIED&&na_coop_receive(rt,zero,&r,&out)==NA_PERMISSION_DENIED,"TEAM and nonzero team required");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));require(na_coop_receive(rt,f.a[1],&r,&out)==NA_NOT_FOUND&&out.sequence==2,"expired messages skipped with cursor");
    q.message_id=2;q.target=0;require(na_coop_send(rt,f.a[0],&q,&out)==NA_DEADLINE_EXCEEDED,"expired retry does not resend");q.message_id=3;auto fresh=Cooperation::send(rt,f.a[0],q);require(fresh.sequence==3&&Cooperation::stats(rt,f.a[0]).messages==1,"expired capacity reclaimed");
    q.message_id=4;q.ttl_ns=0;require(na_coop_send(rt,f.a[0],&q,&out)==NA_INVALID_ARGUMENT,"zero TTL rejected");q.ttl_ns=60000000001ULL;require(na_coop_send(rt,f.a[0],&q,&out)==NA_INVALID_ARGUMENT,"max TTL enforced");q.ttl_ns=1;q.data_size=257;require(na_coop_send(rt,f.a[0],&q,&out)==NA_INVALID_ARGUMENT,"payload bound enforced");
    r.after_sequence=UINT64_MAX;require(na_coop_receive(rt,f.a[1],&r,&out)==NA_INVALID_ARGUMENT,"future cursor rejected");
    na_status code=0;std::thread t([&]{code=na_coop_close(rt,f.host);});t.join();require(code==NA_WRONG_THREAD,"owner close enforced");
}
void claims(){
    Fixture f;auto rt=f.rt.handle();auto q=request(1);auto v=Cooperation::claim(rt,f.a[0],q);auto out=sized<na_coop_claim_view>();
    require(v.owner==f.a[0]&&v.state==NA_COOP_HELD,"first commit wins");auto dup=Cooperation::claim(rt,f.a[0],q);require(dup.version==v.version&&dup.expires_monotonic_ns==v.expires_monotonic_ns,"duplicate not renewed");
    q.ttl_ns--;require(na_coop_claim(rt,f.a[0],&q,&out)==NA_CONFLICT,"changed retry rejected");q=request(1,1,v.version);require(na_coop_claim(rt,f.a[1],&q,&out)==NA_CONFLICT&&out.owner==f.a[0],"contender cannot take held claim");
    auto change=na_coop_change{sizeof(na_coop_change),1,NA_COOP_RELEASE,0,1,v.version};require(na_coop_update(rt,f.a[1],&change,&out)==NA_PERMISSION_DENIED,"only owner release");--change.expected_version;require(na_coop_update(rt,f.a[0],&change,&out)==NA_CONFLICT,"stale token rejected");change.expected_version=v.version;auto released=Cooperation::update(rt,f.a[0],change);
    q=request(2,1,released.version);v=Cooperation::claim(rt,f.a[1],q);change.expected_version=released.version;require(na_coop_update(rt,f.a[0],&change,&out)==NA_PERMISSION_DENIED,"old owner cannot release new lease");
    change.expected_version=v.version;change.operation=NA_COOP_COMPLETE;v=Cooperation::update(rt,f.a[1],change);require(v.state==NA_COOP_DONE&&!v.owner,"task complete terminal");q=request(3,1,v.version);require(na_coop_claim(rt,f.a[0],&q,&out)==NA_CONFLICT,"completed task not reacquired");
    auto resolution=na_coop_resolution{sizeof(na_coop_resolution),1,1,v.version,f.a[0],1000000000};require(na_coop_resolve(rt,f.a[0],&resolution,&out)==NA_PERMISSION_DENIED,"ordinary role cannot resolve");
    auto resource=request(4,2,0,2,20000000);auto lease=Cooperation::claim(rt,f.a[0],resource);change={sizeof(change),2,NA_COOP_COMPLETE,0,2,lease.version};require(na_coop_update(rt,f.a[0],&change,&out)==NA_INVALID_ARGUMENT,"resource cannot be completed");
    auto contender=request(7,2,lease.version,2);require(na_coop_claim(rt,f.a[1],&contender,&out)==NA_CONFLICT&&out.owner==f.a[0],"resource contention preserves current owner");
    q=request(5,3);require(na_coop_claim(rt,f.a[0],&q,&out)==NA_CAPACITY_EXCEEDED,"claim table bounded with tombstones");
    std::this_thread::sleep_for(std::chrono::milliseconds(25));auto query=na_coop_claim_query{sizeof(na_coop_claim_query),2,2};auto expired=Cooperation::inspect(rt,f.a[1],query);require(!expired.owner&&expired.version!=lease.version,"lease expiry fences token");require(na_coop_claim(rt,f.a[0],&resource,&out)==NA_CONFLICT,"expired retry cannot reexecute");
    q=request(6,2,expired.version,2);v=Cooperation::claim(rt,f.a[1],q);f.life.unbind(f.a[1]);auto orphan=Cooperation::inspect(rt,f.a[0],query);require(!orphan.owner&&orphan.version>v.version,"dead actor releases resource");
    auto other=f.bind(6,3,8);query.kind=1;query.key=1;require(na_coop_inspect(rt,other,&query,&out)==NA_NOT_FOUND,"other team cannot inspect claim");
    auto pause=lifecycle_event(NA_HOST_PAUSE,1,3);f.life.event(f.host,pause);q=request(7,2,orphan.version,2);require(na_coop_claim(rt,f.a[0],&q,&out)==NA_PAUSED,"paused mutation rejected");require(Cooperation::stats(rt,f.a[0]).claims==2,"paused reads available");
    f.life.event(f.host,lifecycle_event(NA_HOST_RESUME,2,3));f.life.event(f.host,lifecycle_event(NA_HOST_WORLD_CHANGED,3,4));require(na_coop_inspect(rt,f.a[0],&query,&out)==NA_INVALID_HANDLE,"old world actor invalid");auto spawn=lifecycle_event(NA_HOST_ENTITY_ADDED,4,4);spawn.entity_id=101;spawn.entity_generation=20;f.life.event(f.host,spawn);auto s=f.life.session(f.host,{sizeof(na_session_config),2,3,0,7});auto a=f.life.bind(s,{sizeof(na_agent_binding),3,101,20});require(na_coop_inspect(rt,a,&query,&out)==NA_NOT_FOUND&&Cooperation::stats(rt,a).claims==0,"world clears prior state and capacity");
    auto newq=request(1);auto nv=Cooperation::claim(rt,a,newq);require(nv.version>v.version,"tokens monotonic across world reset");
}
void resolution(){
    Fixture f;auto rt=f.rt.handle();auto a=f.bind(6,15),b=f.bind(7,15);auto q=request(1);auto v=Cooperation::claim(rt,a,q);auto out=sized<na_coop_claim_view>();auto r=na_coop_resolution{sizeof(na_coop_resolution),1,1,v.version,b,1000000000};na_status code=0;std::thread t([&]{code=na_coop_resolve(rt,a,&r,&out);});t.join();require(code==NA_WRONG_THREAD,"resolver host affinity");
    auto moved=Cooperation::resolve(rt,a,r);require(moved.owner==b&&moved.version>v.version,"application conflict extension transfers with fresh token");require(na_coop_resolve(rt,a,&r,&out)==NA_CONFLICT,"stale resolver rejected");r.expected_version=moved.version;r.target=f.a[0];require(na_coop_resolve(rt,a,&r,&out)==NA_PERMISSION_DENIED,"resolver cannot cross permission classes");r.target=0;r.ttl_ns=0;auto free=Cooperation::resolve(rt,a,r);require(free.state==NA_COOP_AVAILABLE,"resolver reset");
    auto second=lifecycle_config(9,10,3);second.entity_count=1;auto h=f.life.attach(second);Cooperation::open(rt,h,{sizeof(na_coop_config),2,2,2,1000000000});auto s=f.life.session(h,{sizeof(na_session_config),2,15,0,7});auto c=f.life.bind(s,{sizeof(na_agent_binding),15,101,1});auto query=na_coop_claim_query{sizeof(na_coop_claim_query),1,1};require(na_coop_inspect(rt,c,&query,&out)==NA_NOT_FOUND,"same team and world numbers on other host isolated");
    q=request(1,1,0,1,1000000000);Cooperation::claim(rt,c,q);Cooperation::close(rt,h);Cooperation::open(rt,h,{sizeof(na_coop_config),2,2,1,1000000000});require(Cooperation::stats(rt,c).claims==0,"close reopen clears state");
    f.life.detach(h);auto stats=sized<na_coop_stats>();require(na_coop_get_stats(rt,c,&stats)==NA_INVALID_HANDLE,"detached actor invalid");
    Cooperation::close(rt,f.host);Cooperation::open(rt,f.host,{sizeof(na_coop_config),2,2,1,1000000000});auto first=request(1,1,0,1,1000000000);Cooperation::claim(rt,f.a[0],first);auto second_claim=request(1,2,0,1,1000000000);require(na_coop_claim(rt,f.a[1],&second_claim,&out)==NA_CAPACITY_EXCEEDED,"member request history bounded");
    auto invalid=na_coop_config{sizeof(na_coop_config),129,2,2,1000000000};require(na_coop_open(rt,f.host,&invalid)==NA_INVALID_ARGUMENT,"hard configuration bound");
    auto null_query=na_coop_claim_query{sizeof(na_coop_claim_query),1,1};require(na_coop_inspect(rt,f.a[0],nullptr,&out)==NA_INVALID_ARGUMENT&&na_coop_inspect(rt,f.a[0],&null_query,nullptr)==NA_INVALID_ARGUMENT,"null ABI boundaries");out.struct_size=0;require(na_coop_inspect(rt,f.a[0],&null_query,&out)==NA_INVALID_ARGUMENT,"short output boundary");
}
void races(){
    Fixture f;auto rt=f.rt.handle();std::uint64_t version=0;unsigned winners[4]{};
    for(unsigned round=0;round<100;++round){std::atomic<unsigned> ready{0};std::atomic<bool> go{false};std::vector<std::future<std::pair<na_status,na_coop_claim_view>>> calls;
        for(unsigned i=0;i<4;++i)calls.push_back(std::async(std::launch::async,[&,i]{auto q=request(round+1,1,version);auto out=sized<na_coop_claim_view>();++ready;while(!go.load())std::this_thread::yield();auto rc=na_coop_claim(rt,f.a[i],&q,&out);return std::make_pair(rc,out);}));
        while(ready.load()!=4)std::this_thread::yield();
        go=true;unsigned wins=0;na_coop_claim_view held{};
        for(unsigned i=0;i<4;++i){auto r=calls[i].get();require(r.first==NA_OK||r.first==NA_CONFLICT,"race returns deterministic statuses");if(r.first==NA_OK){++wins;++winners[i];held=r.second;}}
        require(wins==1,"exactly one owner per contested task");auto c=na_coop_change{sizeof(na_coop_change),1,NA_COOP_RELEASE,0,1,held.version};version=Cooperation::update(rt,held.owner,c).version;
    }
    std::cout<<"contention: 4 workers, 100 rounds, 400 attempts, 100 unique winners; wins="<<winners[0]<<','<<winners[1]<<','<<winners[2]<<','<<winners[3]<<'\n';
}
#ifdef NA_TEST_MEMORY
void blackboard(){Fixture f;auto rt=f.rt.handle();Memory memory(f.rt);na_memory_config config{};config.struct_size=sizeof(config);config.max_entries=16;auto path=std::filesystem::absolute(std::filesystem::path("cooperation-memory")/std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())).u8string();std::strcpy(config.directory,path.c_str());memory.open(f.host,config);for(unsigned i=0;i<2;++i)memory.bind(f.a[i],{sizeof(na_memory_identity),0,1,101+i});auto u=sized<na_memory_update>();u.scope=NA_MEMORY_TEAM;u.value_size=1;u.data[0]=17;std::strcpy(u.key,"cooperation.goal");auto receipt=memory.put(f.a[0],u);auto q=sized<na_memory_query>();q.scope=NA_MEMORY_TEAM;std::strcpy(q.key,u.key);require(memory.get(f.a[1],q).data[0]==17,"team blackboard shared across actors");auto out=sized<na_memory_receipt>();require(na_memory_put(rt,f.a[1],&u,&out)==NA_CONFLICT,"team blackboard CAS prevents lost update");u.expected_version=receipt.version;u.data[0]=18;memory.put(f.a[1],u);require(memory.get(f.a[0],q).data[0]==18,"second actor contributes shared goal");memory.close(f.host);}
#endif
#endif
}
int main(){try{
    static_assert(sizeof(na_coop_config)==24&&sizeof(na_coop_message_request)==296&&sizeof(na_coop_message)==312,"cooperation C layouts");
#ifdef NA_TEST_COOPERATION
    messages();claims();resolution();races();
#ifdef NA_TEST_MEMORY
    blackboard();
#endif
#else
    auto c=sized<na_coop_config>();auto m=sized<na_coop_message_request>();auto o=sized<na_coop_message>();auto r=sized<na_coop_receive_query>();auto q=sized<na_coop_claim_request>();auto v=sized<na_coop_claim_view>();auto i=sized<na_coop_claim_query>();auto u=sized<na_coop_change>();auto x=sized<na_coop_resolution>();auto s=sized<na_coop_stats>();
    require(na_coop_open(0,0,&c)==NA_UNSUPPORTED&&na_coop_close(0,0)==NA_UNSUPPORTED&&na_coop_send(0,0,&m,&o)==NA_UNSUPPORTED&&na_coop_receive(0,0,&r,&o)==NA_UNSUPPORTED&&na_coop_claim(0,0,&q,&v)==NA_UNSUPPORTED&&na_coop_inspect(0,0,&i,&v)==NA_UNSUPPORTED&&na_coop_update(0,0,&u,&v)==NA_UNSUPPORTED&&na_coop_resolve(0,0,&x,&v)==NA_UNSUPPORTED&&na_coop_get_stats(0,0,&s)==NA_UNSUPPORTED,"all nine disabled operations explicit");
#endif
    std::cout<<"cooperation checks: "<<checks<<" passed\n";return 0;
}catch(const std::exception& e){std::cerr<<"check "<<checks<<": "<<e.what()<<'\n';return 1;}}
