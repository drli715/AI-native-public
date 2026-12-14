#include "memory.hpp"
#include "lifecycle_fixture.hpp"
#include "game.hpp"
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#include <windows.h>
#include <psapi.h>
using Clock=std::chrono::steady_clock;
std::uint64_t nanos(Clock::duration d) { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()); }
void must(bool b,const char* text) { if(!b) throw std::runtime_error(text); }
struct Barrier {
    std::mutex mutex; std::condition_variable cv; unsigned count=0,generation=0; bool cancelled=false;
    void wait() { std::unique_lock<std::mutex> l(mutex); auto g=generation; if(cancelled) throw std::runtime_error("cancelled"); if(++count==3) { count=0; ++generation; cv.notify_all(); } else cv.wait(l,[&]{return cancelled||g!=generation;}); if(cancelled) throw std::runtime_error("cancelled"); }
    void cancel() { std::lock_guard<std::mutex> l(mutex); cancelled=true; cv.notify_all(); }
};
std::uint64_t private_bytes() { PROCESS_MEMORY_COUNTERS_EX m{}; m.cb=sizeof(m); must(K32GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),sizeof(m))!=0,"memory query"); return std::max<std::uint64_t>(m.PrivateUsage,m.PeakPagefileUsage); }
void put64(std::uint8_t* out,std::uint64_t v) { std::memcpy(out,&v,sizeof(v)); }
std::uint64_t get64(const std::uint8_t* in) { std::uint64_t v=0; std::memcpy(&v,in,sizeof(v)); return v; }
struct Context {
    Barrier barrier; std::atomic<bool> abort{false},opened{false},producers_done{false},reopened{false},b_verified{false};
    std::mutex errors_mutex,tickets_mutex; std::vector<std::string> errors;
    struct Ticket { std::uint64_t sequence; Clock::time_point begin; bool measured; };
    std::deque<Ticket> tickets;
    std::array<na_handle,16> agents{}; std::array<na_handle,2> hosts{};
    std::array<std::uint64_t,16> ordinary_versions{},critical_versions{},actions{},fingerprints{},scores{},episodes{},maxima{};
    std::array<std::atomic<std::uint64_t>,16> effect{};
    std::array<std::vector<std::uint64_t>,2> frames,blackboard;
    std::vector<std::uint64_t> ordinary_ns,critical_ns,lock_ns,confirmation_ns;
    std::atomic<std::uint64_t> ordinary_ok{0},critical_ok{0},callback_errors{0},peak_private{0};
    na_memory_stats_data final_stats{}; Clock::time_point start; unsigned seconds=0;
    bool durable=false,game=false;
    void fail(const std::string& e) { { std::lock_guard<std::mutex> l(errors_mutex); errors.push_back(e); } abort=true; barrier.cancel(); }
    void sample_memory() { auto v=private_bytes(); auto prior=peak_private.load(); while(v>prior&&!peak_private.compare_exchange_weak(prior,v)) {} }
};
na_memory_update change(const char* key,unsigned tier,std::uint64_t version,unsigned actor,std::uint64_t ordinal,std::uint64_t effect) {
    na_memory_update u{}; u.struct_size=sizeof(u); u.scope=1; u.tier=tier; u.value_size=1024; u.expected_version=version; std::strcpy(u.key,key); put64(u.data,ordinal); put64(u.data+8,actor); put64(u.data+16,effect); return u;
}
na_memory_query lookup(const char* key) { na_memory_query q{}; q.struct_size=sizeof(q); q.scope=1; std::strcpy(q.key,key); return q; }
void owner(Context& c,native_agent_c::Runtime& runtime,const std::filesystem::path& path,unsigned h) {
    try {
        const auto thread=std::this_thread::get_id(); oss2048::game_srand(20261019+h);
        std::array<oss2048::Game,8> games;
        std::vector<AdapterFixture> fixtures; for(unsigned i=0;i<8;++i) fixtures.emplace_back(3,h+1,2,41+100*(h*8+i));
        native_agent_c::Lifecycle life(runtime); native_agent_c::Memory memory(runtime);
        auto cfg=c.game?oss2048::config(h+1):lifecycle_config(h+1);
        cfg.entity_count=8; for(unsigned i=0;i<8;++i) cfg.entities[i]={101+i,1+i};
        const auto host=life.attach(cfg); c.hosts[h]=host;
        na_memory_config mc{}; mc.struct_size=sizeof(mc); const auto directory=path.u8string(); must(directory.size()<sizeof(mc.directory),"path length"); std::strcpy(mc.directory,directory.c_str());
        if(!h) { memory.open(host,mc); c.opened=true; } else while(!c.opened&&!c.abort) std::this_thread::yield();
        must(!c.abort,"setup aborted");
        std::array<na_handle,2> sessions{};
        for(unsigned i=0;i<2;++i) { na_session_config sc{sizeof(sc),2,3,0,9}; sessions[i]=life.session(host,sc); }
        for(unsigned i=0;i<8;++i) { na_agent_binding b{sizeof(b),3,101+i,1+i}; auto agent=life.bind(sessions[i/4],b); c.agents[h*8+i]=agent; na_memory_identity id{sizeof(id),0,100+i/4,1+i}; memory.bind(agent,id); }
        c.barrier.wait(); unsigned ticks=0; std::array<std::uint64_t,8> volatile_versions{};
        for(unsigned phase=0;phase<2;++phase) {
            c.barrier.wait(); const auto frame_count=c.seconds*60;
            for(unsigned f=0;f<frame_count&&!c.abort;++f) {
                std::this_thread::sleep_until(c.start+std::chrono::nanoseconds(std::uint64_t(f)*1000000000/60)); const auto t=Clock::now();
                auto event=lifecycle_event(NA_HOST_FRAME,++ticks,3); event.host_tick=ticks; event.simulation_ns=std::uint64_t(ticks)*1000000000/60; life.event(host,event);
                for(unsigned i=0;i<8;++i) {
                    const auto index=h*8+i; const auto agent=c.agents[index];
                    const auto exchange=[&](const na_dispatch& d,na_command_reply& r)->na_status {
                        if(std::this_thread::get_id()!=thread||d.entity_id!=101+i) { ++c.callback_errors; return NA_WRONG_THREAD; }
                        return c.game?games[i].exchange(d.packet,r):fixtures[i].exchange(d.packet,r);
                    };
                    auto req=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_OBSERVE,std::uint64_t(ticks)*2-1);
                    auto observed=life.dispatch(agent,req,exchange); must(observed.status==0&&observed.value.outcome_known,"observation");
                    req=lifecycle_request(runtime.handle(),agent,NA_ADAPTER_EXECUTE,std::uint64_t(ticks)*2);
                    std::uint64_t before=c.game?games[i].fingerprint():static_cast<std::uint64_t>(fixtures[i].value());
                    if(c.game) {
                        const auto legal=static_cast<unsigned>(observed.value.observation.state[1].value.integer);
                        std::strcpy(req.action.capability,legal?"tiles.move":"tiles.restart"); req.action.parameter_count=legal?1:0;
                        unsigned d=f%4; if(legal) while(!(legal&(1u<<d))) d=(d+1)%4;
                        std::strcpy(req.action.parameters[0].name,"direction"); req.action.parameters[0].value.integer=d;
                    }
                    auto result=life.dispatch(agent,req,exchange); must(result.status==0&&result.value.outcome_known&&result.value.state==NA_SUCCEEDED,"actual action"); ++c.actions[index];
                    const auto value=c.game?games[i].fingerprint():static_cast<std::uint64_t>(fixtures[i].value()); must(value!=before,"action must change state"); c.effect[index]=value;
                    const auto b=Clock::now(); auto u=change("frame",0,volatile_versions[i],index,c.actions[index],value); volatile_versions[i]=memory.put(agent,u).version;
                    auto read=memory.get(agent,lookup("frame")); must(get64(read.data+16)==value&&!read.durable,"frame blackboard");
                    if(phase) c.blackboard[h].push_back(nanos(Clock::now()-b));
                }
                if(phase) c.frames[h].push_back(nanos(Clock::now()-t));
            }
            while(!c.producers_done&&!c.abort) std::this_thread::yield();
            if(!h&&!c.abort) { memory.flush(host); c.final_stats=memory.stats(host); if(!phase) memory.checkpoint(host); }
            c.barrier.wait();
        }
        std::array<std::uint64_t,8> before{}; for(unsigned i=0;i<8;++i) before[i]=c.game?games[i].fingerprint():static_cast<std::uint64_t>(fixtures[i].value());
        if(!h) { memory.checkpoint(host); memory.close(host); memory.open(host,mc); c.reopened=true; } else while(!c.reopened&&!c.abort) std::this_thread::yield();
        must(!c.abort,"reopen aborted");
        for(unsigned i=0;i<8;++i) {
            const auto index=h*8+i; const auto agent=c.agents[index]; na_memory_identity id{sizeof(id),0,100+i/4,1+i}; memory.bind(agent,id);
            for(const auto* key:{"frame","ordinary","critical"}) {
                na_memory_value v{}; v.struct_size=sizeof(v); auto q=lookup(key); const auto rc=na_memory_get(runtime.handle(),agent,&q,&v);
                if(std::strcmp(key,"frame")==0||!c.durable) must(rc==NA_NOT_FOUND,"volatile disappearance");
                else { must(rc==0&&v.durable&&get64(v.data+8)==index,"persistent identity"); must(v.version==(std::strcmp(key,"ordinary")==0?c.ordinary_versions[index]:c.critical_versions[index]),"version restored"); }
            }
            const auto value=c.game?games[i].fingerprint():static_cast<std::uint64_t>(fixtures[i].value()); must(value==before[i],"memory recovery cannot change game"); c.fingerprints[index]=value;
            c.scores[index]=c.game?games[i].score:value; c.episodes[index]=c.game?games[i].episodes:1; c.maxima[index]=c.game?games[i].maximum():0;
        }
        if(h) c.b_verified=true; else { while(!c.b_verified&&!c.abort) std::this_thread::yield(); memory.close(host); }
        life.detach(host);
    } catch(const std::exception& e) { c.fail(e.what()); }
}
void array(const std::vector<std::uint64_t>& v) { std::cout<<'['; for(std::size_t i=0;i<v.size();++i) { if(i) std::cout<<','; std::cout<<v[i]; } std::cout<<']'; }
template<std::size_t N> void fixed(const std::array<std::uint64_t,N>& v) { array({v.begin(),v.end()}); }
int wmain(int argc,wchar_t** argv) {
    if(argc!=4) return 2;
    Context c; c.game=std::wstring(argv[1])==L"2048"; c.durable=std::wstring(argv[2])==L"durable";
    const auto path=std::filesystem::absolute(argv[3]); oss2048::prime();
    native_agent_c::Runtime runtime(16); native_agent_c::Memory memory(runtime);
    std::array<std::thread,2> owners{std::thread(owner,std::ref(c),std::ref(runtime),std::cref(path),0),std::thread(owner,std::ref(c),std::ref(runtime),std::cref(path),1)};
    try {
        c.barrier.wait(); c.sample_memory();
        for(unsigned phase=0;phase<2;++phase) {
            c.seconds=phase?5:2; c.start=Clock::now()+std::chrono::milliseconds(40); c.producers_done=false;
            const auto producer=[&](bool critical) {
                try {
                    const auto rate=critical?100:10000; const auto count=c.seconds*rate;
                    for(unsigned i=0;i<count&&!c.abort;++i) {
                        std::this_thread::sleep_until(c.start+std::chrono::nanoseconds(std::uint64_t(i)*1000000000/rate)); const auto t=Clock::now(); const auto actor=i%16;
                        auto& version=critical?c.critical_versions[actor]:c.ordinary_versions[actor]; auto u=change(critical?"critical":"ordinary",c.durable?(critical?2:1):0,version,actor,i,c.effect[actor]);
                        auto receipt=memory.put(c.agents[actor],u); version=receipt.version; const auto ended=Clock::now();
                        if(phase) { if(critical) { ++c.critical_ok; c.critical_ns.push_back(nanos(ended-t)); } else { ++c.ordinary_ok; c.ordinary_ns.push_back(nanos(ended-t)); c.lock_ns.push_back(receipt.lock_wait_ns); } }
                        if(c.durable&&!critical) { std::lock_guard<std::mutex> lock(c.tickets_mutex); must(c.tickets.size()<4096,"confirmation tracking bound"); c.tickets.push_back({receipt.sequence,t,phase!=0}); }
                    }
                } catch(const std::exception& e) {
                    try {
                        const auto s=memory.stats(c.hosts[0]); std::ostringstream msg;
                        msg<<e.what()<<" health="<<s.health<<" durable="<<s.durable_sequence<<" last="<<s.last_sequence<<" ordinary_pending="<<s.ordinary_pending<<" critical_pending="<<s.critical_pending<<" oldest_ns="<<s.oldest_pending_ns<<" max_persist_ns="<<s.max_persist_ns<<" flushes="<<s.flushes;
                        c.fail(msg.str());
                    } catch(...) { c.fail(e.what()); }
                }
            };
            std::thread ordinary(producer,false),critical(producer,true);
            std::thread monitor([&] {
                try {
                    while(!c.abort) {
                        const auto stats=memory.stats(c.hosts[0]);
                        if(stats.health) {
                            std::ostringstream message; message<<"persistence health="<<stats.health<<" accepted="<<stats.accepted<<" durable="<<stats.durable_sequence<<" last="<<stats.last_sequence<<" ordinary_pending="<<stats.ordinary_pending<<" critical_pending="<<stats.critical_pending<<" oldest_ns="<<stats.oldest_pending_ns<<" max_persist_ns="<<stats.max_persist_ns<<" flushes="<<stats.flushes;
                            c.fail(message.str()); break;
                        }
                        const auto now=Clock::now();
                        bool empty=false; { std::lock_guard<std::mutex> lock(c.tickets_mutex); while(!c.tickets.empty()&&c.tickets.front().sequence<=stats.durable_sequence) { auto ticket=c.tickets.front(); c.tickets.pop_front(); if(ticket.measured) c.confirmation_ns.push_back(nanos(now-ticket.begin)); } empty=c.tickets.empty(); }
                        c.sample_memory(); if(c.producers_done&&empty) break; std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                } catch(const std::exception& e) { c.fail(e.what()); }
            });
            try { c.barrier.wait(); } catch(...) { c.abort=true; }
            ordinary.join(); critical.join(); c.producers_done=true; monitor.join(); c.barrier.wait();
        }
    } catch(const std::exception& e) { c.fail(e.what()); }
    for(auto& t:owners) t.join();
    const auto& s=c.final_stats;
    std::cout<<"{\"status\":\""<<(c.abort?"failed":"passed")<<"\",\"game\":\""<<(c.game?"2048":"fixture")<<"\",\"durable\":"<<(c.durable?"true":"false")<<",\"ordinary_ok\":"<<c.ordinary_ok<<",\"critical_ok\":"<<c.critical_ok<<",\"callback_errors\":"<<c.callback_errors<<",\"private_committed_peak\":"<<c.peak_private<<",\"ordinary_peak\":"<<s.ordinary_peak<<",\"critical_peak\":"<<s.critical_peak<<",\"max_persist_ns\":"<<s.max_persist_ns<<",\"journal_bytes\":"<<s.journal_bytes<<",\"watermark\":"<<s.durable_sequence<<",\"last_sequence\":"<<s.last_sequence<<",\"actions\":"; fixed(c.actions);
    std::cout<<",\"fingerprints\":"; fixed(c.fingerprints); std::cout<<",\"scores\":"; fixed(c.scores); std::cout<<",\"episodes\":"; fixed(c.episodes); std::cout<<",\"maximum_tiles\":"; fixed(c.maxima);
    for(unsigned h=0;h<2;++h) { std::cout<<",\"frame_ns_"<<h<<"\":"; array(c.frames[h]); std::cout<<",\"blackboard_ns_"<<h<<"\":"; array(c.blackboard[h]); }
    std::cout<<",\"ordinary_ns\":"; array(c.ordinary_ns); std::cout<<",\"critical_ns\":"; array(c.critical_ns); std::cout<<",\"lock_wait_ns\":"; array(c.lock_ns); std::cout<<",\"ordinary_confirmation_upper_ns\":"; array(c.confirmation_ns);
    std::cout<<",\"errors\":["; for(std::size_t i=0;i<c.errors.size();++i) { if(i) std::cout<<','; std::cout<<'"'<<c.errors[i]<<'"'; } std::cout<<"]}\n";
    return c.abort?1:0;
}
