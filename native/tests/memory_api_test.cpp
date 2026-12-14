#include "memory.hpp"
#include "lifecycle_fixture.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <thread>
#include <vector>
namespace {
unsigned checks=0;
void expect(bool b) { ++checks; if(!b) throw std::runtime_error("memory API check "+std::to_string(checks)); }
[[maybe_unused]] na_memory_update update(const char* key,std::uint32_t scope,std::uint32_t tier,std::uint64_t version,unsigned char value) {
    na_memory_update u{}; u.struct_size=sizeof(u); u.scope=scope; u.tier=tier; u.expected_version=version; u.value_size=1024; std::strcpy(u.key,key); u.data[0]=value; return u;
}
[[maybe_unused]] na_memory_query query(const char* key,std::uint32_t scope) { na_memory_query q{}; q.struct_size=sizeof(q); q.scope=scope; std::strcpy(q.key,key); return q; }
}
int main() {
    try {
        static_assert(sizeof(na_memory_config)==528&&sizeof(na_memory_identity)==24&&sizeof(na_memory_query)==72,"memory metadata layouts");
        static_assert(sizeof(na_memory_update)==1112&&sizeof(na_memory_receipt)==32&&sizeof(na_memory_value)==1056&&sizeof(na_memory_stats_data)==120,"memory data layouts");
        static_assert(offsetof(na_memory_update,data)==88&&offsetof(na_memory_value,data)==32,"memory offsets");
        native_agent_c::Runtime rt(32); const auto runtime=rt.handle();
#ifndef NA_WITH_PERSISTENCE
        expect(na_memory_open(runtime,0,nullptr)==NA_UNSUPPORTED);
        expect(na_memory_close(runtime,0)==NA_UNSUPPORTED&&na_memory_bind(runtime,0,nullptr)==NA_UNSUPPORTED);
        expect(na_memory_put(runtime,0,nullptr,nullptr)==NA_UNSUPPORTED&&na_memory_get(runtime,0,nullptr,nullptr)==NA_UNSUPPORTED);
        expect(na_memory_stats(runtime,0,nullptr)==NA_UNSUPPORTED&&na_memory_flush(runtime,0)==NA_UNSUPPORTED&&na_memory_checkpoint(runtime,0)==NA_UNSUPPORTED);
#else
        auto hc=lifecycle_config(); hc.manifest.directions=15; hc.manifest.mappings[0].directions=15; hc.manifest.requirements[0].directions=15;
        hc.entity_count=16; for(unsigned i=0;i<16;++i) hc.entities[i]={101+i,1+i};
        na_handle host=0; native_agent_c::check(na_host_attach(runtime,&hc,&host));
        na_session_config sc{sizeof(sc),2,15,0,9};
        na_handle session=0; native_agent_c::check(na_session_create(runtime,host,&sc,&session));
        const auto bind=[&](na_handle s,unsigned index,unsigned permissions) { na_agent_binding b{sizeof(b),permissions,101+index,1+index}; na_handle agent=0; native_agent_c::check(na_agent_bind(runtime,s,&b,&agent)); return agent; };
        const auto a=bind(session,0,3),b=bind(session,1,3),high=bind(session,2,15),player=bind(session,3,1);
        native_agent_c::Memory memory(rt); na_memory_config config{}; config.struct_size=sizeof(config);
        const auto path=std::filesystem::absolute(std::filesystem::path("memory-api")/std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())).u8string();
        std::strcpy(config.directory,path.c_str()); memory.open(host,config);
        na_memory_identity id{sizeof(id),0,100,200}; memory.bind(a,id); memory.bind(a,id);
        expect(na_memory_open(runtime,host,&config)==NA_BUSY);
        id.actor_key=201; memory.bind(b,id); memory.bind(high,id); memory.bind(player,id);
        auto u=update("private",1,0,0,7); expect(memory.put(a,u).version==1);
        auto q=query("private",1); expect(memory.get(a,q).data[0]==7);
        na_memory_value value{}; value.struct_size=sizeof(value);
        expect(na_memory_get(runtime,b,&q,&value)==NA_NOT_FOUND&&value.value_size==0);
        u=update("session",2,2,0,8); memory.put(a,u); q=query("session",2);
        expect(memory.get(b,q).data[0]==8&&memory.get(b,q).durable);
        expect(na_memory_get(runtime,high,&q,&value)==NA_NOT_FOUND);
        u=update("session",2,2,1,9); expect(memory.put(b,u).version==2);
        na_memory_receipt receipt{}; receipt.struct_size=sizeof(receipt);
        expect(na_memory_put(runtime,b,&u,&receipt)==NA_CONFLICT&&receipt.version==0);
        q=query("team",3); expect(na_memory_get(runtime,player,&q,&value)==NA_PERMISSION_DENIED);
        u=update("team",3,1,0,10); memory.put(a,u); memory.flush(host); expect(memory.get(b,q).durable);
        na_handle second=0; native_agent_c::check(na_session_create(runtime,host,&sc,&second)); const auto c=bind(second,4,3);
        id={sizeof(id),0,100,202}; expect(na_memory_bind(runtime,c,&id)==NA_CONFLICT);
        id.session_key=101; memory.bind(c,id); expect(memory.get(c,q).data[0]==10);
        q=query("session",2); expect(na_memory_get(runtime,c,&q,&value)==NA_NOT_FOUND);
        id={sizeof(id),0,101,203}; expect(na_memory_bind(runtime,b,&id)==NA_CONFLICT);
        auto worker=std::async(std::launch::async,[&] { return na_memory_bind(runtime,a,&id); }); expect(worker.get()==NA_WRONG_THREAD);
        worker=std::async(std::launch::async,[&] { return na_memory_close(runtime,host); }); expect(worker.get()==NA_WRONG_THREAD);
        // Concurrent session CAS through the public ABI. Every success changes
        // one byte modulo256; the full uint64 version proves no lost updates.
        u=update("cas",2,0,0,0); memory.put(a,u);
        std::atomic<unsigned> failures{0}; std::vector<std::thread> threads;
        for(unsigned i=0;i<8;++i) threads.emplace_back([&] {
            for(unsigned n=0;n<100;++n) for(;;) {
                auto cq=query("cas",2); na_memory_value current{}; current.struct_size=sizeof(current);
                if(na_memory_get(runtime,a,&cq,&current)) { ++failures; break; }
                auto change=update("cas",2,0,current.version,static_cast<unsigned char>(current.data[0]+1));
                na_memory_receipt r{}; r.struct_size=sizeof(r); const auto rc=na_memory_put(runtime,a,&change,&r);
                if(rc==NA_OK) break;
                if(rc!=NA_CONFLICT) { ++failures; break; }
            }
        });
        for(auto& t:threads) t.join();
        expect(failures==0&&memory.get(a,query("cas",2)).version==801);
        memory.checkpoint(host); const auto before=memory.stats(host); expect(before.journal_bytes==32&&before.durable_sequence==before.last_sequence);
        memory.close(host); memory.open(host,config); id={sizeof(id),0,100,200}; memory.bind(a,id);
        expect(memory.get(a,query("session",2)).data[0]==9);
        q=query("private",1); expect(na_memory_get(runtime,a,&q,&value)==NA_NOT_FOUND);
        native_agent_c::check(na_agent_unbind(runtime,a)); expect(na_memory_get(runtime,a,&q,&value)==NA_INVALID_HANDLE);
        const auto replacement=bind(session,0,3); memory.bind(replacement,id); expect(memory.get(replacement,query("session",2)).data[0]==9);
        auto e=lifecycle_event(NA_HOST_WORLD_CHANGED,1,4); native_agent_c::check(na_host_event(runtime,host,&e));
        q=query("session",2); expect(na_memory_get(runtime,replacement,&q,&value)==NA_INVALID_HANDLE);
        e=lifecycle_event(NA_HOST_ENTITY_ADDED,2,4); e.entity_id=101; e.entity_generation=1; native_agent_c::check(na_host_event(runtime,host,&e));
        native_agent_c::check(na_session_create(runtime,host,&sc,&session)); const auto fresh=bind(session,0,3); memory.bind(fresh,id);
        expect(na_memory_get(runtime,fresh,&q,&value)==NA_NOT_FOUND);
        memory.close(host); native_agent_c::check(na_host_detach(runtime,host));
#endif
        std::cout<<"memory public ABI: "<<checks<<" checks passed\n"; return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
