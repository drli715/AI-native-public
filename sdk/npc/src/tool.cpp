#include "npc/kit.h"
#include "native_agent/c_api.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <thread>
#include <cstring>
int count=0;
void expect(const char* n,uint32_t a,uint32_t e=0){++count;std::cout<<"{\"check\":\""<<n<<"\",\"actual\":"<<a<<",\"expected\":"<<e<<",\"passed\":"<<(a==e?"true":"false")<<"}\n";if(a!=e)throw std::runtime_error(n);}
npc_config config(const std::filesystem::path& dir){npc_config c{};c.size=sizeof(c);c.version=1;c.permissions=1;c.features=111;c.instance=24001;c.world=24001;c.campaign=24001;c.action_limit=1000;for(unsigned i=0;i<4;++i)c.actors[i]={101+i,i+1,0,double(i*3),0};auto s=dir.u8string();std::strcpy(c.directory,s.c_str());return c;}
npc_memory recall(uint64_t h,uint64_t id){npc_memory m{};m.size=sizeof(m);expect("self-recall",npc_recall(h,id,id,&m));return m;}
npc_event event(uint64_t h,uint64_t id,uint32_t kind,uint64_t source,int value){auto m=recall(h,id);return {sizeof(npc_event),kind,24001,id,source,m.last_event+1,m.version,value,0};}
npc_observation observe(uint64_t tick){npc_observation o{};o.size=sizeof(o);o.world=24001;o.tick=tick;for(unsigned i=0;i<4;++i)o.x[i]=double(i*3)-1;return o;}
int main(int argc,char** argv){try{
    if(argc<2||(std::string(argv[1])!="verify"&&std::string(argv[1])!="preflight")){std::cerr<<"npc-tool preflight|verify [new-save-directory]\n";return 2;}
    auto c=config(std::filesystem::absolute(argc>2?argv[2]:"npc-contract-save"));char gaps[256]{};expect("preflight",npc_preflight(&c,gaps,sizeof(gaps)));std::cout<<"{\"requirements\":\""<<gaps<<"\"}\n";if(std::string(argv[1])=="preflight")return 0;
    uint64_t h=0;auto bad=c;expect("null",npc_open(nullptr,&h),1);bad.version=2;expect("version",npc_open(&bad,&h),1);bad=c;bad.permissions=5;expect("QA-denied",npc_open(&bad,&h),7);bad.permissions=9;expect("admin-denied",npc_open(&bad,&h),7);bad=c;bad.actors[1].id=101;expect("duplicate-identity",npc_open(&bad,&h),16);bad=c;bad.actors[0].role=5;expect("bad-role",npc_open(&bad,&h),1);
    for(unsigned f:{1u,2u,4u,8u,32u,64u}){bad=c;bad.features&=~f;expect("missing-feature",npc_open(&bad,&h),9);}expect("open",npc_open(&c,&h));uint64_t other=0;expect("directory-exclusive",npc_open(&c,&other),17);
    uint32_t status=0;std::thread t([&]{npc_stats s{};s.size=sizeof(s);status=npc_get_stats(h,&s);});t.join();expect("owner-thread",status,13);
    for(unsigned i=0;i<4;++i){auto id=101+i;auto e=event(h,id,1,id,8101+i);expect("private-update",npc_remember(h,&e));expect("idempotent",npc_remember(h,&e));auto changed=e;changed.value++;expect("mutated-retry",npc_remember(h,&changed),16);auto m=recall(h,id);expect("private-value",m.private_code,8101+i);m.size=sizeof(m);expect("other-private-denied",npc_recall(h,id,101+(i+1)%4,&m),7);expect("denial-clears-output",m.private_code,0);e=event(h,id,3,101+(i+1)%4,7);expect("directed-help",npc_remember(h,&e));m=recall(h,id);expect("directed-trust",m.trust[(i+1)%4],7);expect("unrelated-trust",m.trust[(i+2)%4],0);}
    auto e=event(h,101,1,102,1);expect("private-source-forgery",npc_remember(h,&e),7);e=event(h,101,2,102,1);expect("public-source-forgery",npc_remember(h,&e),7);e=event(h,101,1,101,1);e.world++;expect("wrong-world",npc_remember(h,&e),6);e.world--;e.expected_version=0;expect("CAS-conflict",npc_remember(h,&e),16);
    uint64_t ticket=0;expect("offline-dialogue",npc_dialogue_start(h,101,&ticket),9);expect("bad-provider",npc_dialogue_open(h,3,"",10),1);expect("missing-credential",npc_dialogue_open(h,1,"Z:/missing.env",10),1);
    npc_decision d[4]{};for(auto& v:d)v.size=sizeof(v);auto o=observe(1);o.x[0]=std::numeric_limits<double>::quiet_NaN();expect("nan-observation",npc_tick(h,&o,d),1);o=observe(1);o.world++;expect("stale-world",npc_tick(h,&o,d),6);o.world--;expect("local-tick",npc_tick(h,&o,d));for(unsigned i=0;i<4;++i){expect("actual-move",d[i].kind,1);expect("running",npc_feedback(h,101+i,d[i].action,2));expect("hold",npc_interrupt(h,101+i,1));}
    o.tick=2;expect("interrupt-tick",npc_tick(h,&o,d));for(unsigned i=0;i<4;++i){expect("cancel-kind",d[i].kind,4);expect("cancel-not-success",npc_feedback(h,101+i,d[i].action,3),16);expect("cancel-confirmed",npc_feedback(h,101+i,d[i].action,6));}expect("stale-observation",npc_tick(h,&o,d),12);expect("checkpoint",npc_checkpoint(h));npc_stats stats{};stats.size=sizeof(stats);expect("stats",npc_get_stats(h,&stats));expect("four-entries",stats.entries,4);expect("close",npc_close(h));expect("retired",npc_get_stats(h,&stats),3);na_runtime_info ri{sizeof(ri),0,0};expect("core-drained",na_runtime_get_info(stats.runtime,&ri),3);
    expect("reopen",npc_open(&c,&h));for(unsigned i=0;i<4;++i){auto m=recall(h,101+i);expect("saved-private",m.private_code,8101+i);expect("saved-relation",m.trust[(i+1)%4],7);expect("saved-budget",m.actions,1);}expect("reclose",npc_close(h));
    bad=c;bad.actors[0].role=4;expect("role-change",npc_open(&bad,&h),16);bad=c;bad.campaign++;expect("campaign-change",npc_open(&bad,&h),16);bad=c;bad.world++;expect("world-change",npc_open(&bad,&h),16);bad=c;bad.actors[0].id++;expect("identity-change",npc_open(&bad,&h),16);
    std::ofstream corrupt(std::filesystem::u8path(c.directory)/"npc.identity",std::ios::binary|std::ios::trunc);corrupt<<"bad";corrupt.close();expect("corrupt-identity",npc_open(&c,&h),19);
    auto unknown=config(std::filesystem::absolute("npc-unknown-save"));expect("unknown-open",npc_open(&unknown,&h));o=observe(1);expect("unknown-tick",npc_tick(h,&o,d));for(unsigned i=0;i<4;++i)expect("unknown-reply",npc_feedback(h,101+i,d[i].action,7));o.tick=2;expect("unknown-no-dispatch",npc_tick(h,&o,d),16);expect("unknown-close",npc_close(h));expect("unknown-restore-rejected",npc_open(&unknown,&h),16);
    std::cout<<"{\"status\":\"passed\",\"checks\":"<<count<<",\"LLM_calls\":0}\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';std::_Exit(1);}}
