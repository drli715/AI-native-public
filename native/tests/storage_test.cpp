#include "memory_store.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

using namespace native_agent::storage;
using Clock=std::chrono::steady_clock;
namespace {
unsigned checks=0;
void require(bool b,const char* label) { ++checks; if(!b) throw std::runtime_error(label); }
Principal principal(std::uint64_t actor=1,std::uint64_t session=1) { return {1,2,3,9,session,actor,2}; }
std::vector<std::uint8_t> payload(std::uint64_t n) {
    std::vector<std::uint8_t> v(1024,static_cast<std::uint8_t>(n));
    for(unsigned i=0;i<8;++i) v[i]=static_cast<std::uint8_t>(n>>(i*8));
    return v;
}
std::uint64_t number(const Value& v) { std::uint64_t n=0; for(unsigned i=0;i<8&&i<v.bytes.size();++i) n|=std::uint64_t(v.bytes[i])<<(i*8); return n; }
Config config(const std::filesystem::path& dir) { Config c; c.directory=dir; return c; }
std::filesystem::path fresh(const std::filesystem::path& dir) {
    return dir/std::to_string(Clock::now().time_since_epoch().count());
}
void unit(const std::filesystem::path& base) {
    const auto dir=fresh(base); auto p=principal();
    {
        const auto path=fresh(base); auto c=config(path); c.fault=[](const char* stage) { return std::strcmp(stage,"reserve")!=0; }; bool failed=false;
        try { MemoryStore s(c); } catch(const StoreError& e) { failed=e.code()==Code::io_error; }
        require(failed,"allocation failure is explicit");
        MemoryStore recovered(config(path)); require(recovered.stats().health==Code::ok,"allocation failure releases file lock");
    }
    {
        const auto bad=fresh(base); std::filesystem::create_directories(bad/"events.naj"); bool io=false;
        try { MemoryStore s(config(bad)); } catch(const StoreError& e) { io=e.code()==Code::io_error; }
        require(io,"journal path error is I/O failure rather than busy");
    }
    {
        MemoryStore s(config(dir)); Value v;
        require(s.get(p,Scope::actor,"task",v)==Code::not_found,"empty");
        require(s.put(p,Scope::actor,"task",payload(1),0,Tier::memory).code==Code::ok,"create memory");
        require(s.put(p,Scope::actor,"task",payload(2),0,Tier::memory).code==Code::conflict,"CAS conflict");
        require(s.put(p,Scope::actor,"task",payload(2),1,Tier::ordinary).code==Code::conflict,"tier immutable");
        require(s.put(p,Scope::actor,"task",payload(2),1,Tier::memory).version==2,"CAS advances");
        require(s.get(p,Scope::actor,"task",v)==Code::ok&&number(v)==2&&!v.durable,"memory read");
        require(s.get(principal(2),Scope::actor,"task",v)==Code::not_found,"actor isolation");
        require(s.get(principal(1,2),Scope::actor,"task",v)==Code::not_found,"private session isolation");
        require(s.put(p,Scope::session,"shared",payload(3),0,Tier::ordinary).code==Code::ok,"ordinary create");
        require(s.get(principal(2),Scope::session,"shared",v)==Code::ok&&number(v)==3,"session share");
        require(s.get(principal(2,2),Scope::session,"shared",v)==Code::not_found,"session isolation");
        require(s.put(p,Scope::team,"team",payload(4),0,Tier::critical).code==Code::ok,"critical commit");
        require(s.get(principal(2,2),Scope::team,"team",v)==Code::ok&&v.durable,"team cross session share");
        for(int dimension=0;dimension<5;++dimension) {
            auto other=p;
            if(dimension==0) other.host++;
            if(dimension==1) other.instance++;
            if(dimension==2) other.world++;
            if(dimension==3) other.direction=1;
            if(dimension==4) other.team++;
            require(s.get(other,Scope::team,"team",v)==Code::not_found,"team namespace isolation");
        }
        auto invalid=p; invalid.team=0;
        require(s.put(invalid,Scope::team,"x",{},0,Tier::memory).code==Code::invalid,"no team");
        invalid=p; invalid.direction=3;
        require(s.put(invalid,Scope::actor,"x",{},0,Tier::memory).code==Code::invalid,"invalid direction");
        require(s.put(p,Scope::actor,"../key",{},0,Tier::memory).code==Code::invalid,"invalid key");
        require(s.put(p,Scope::actor,"oversized",std::vector<std::uint8_t>(1025),0,Tier::memory).code==Code::invalid,"oversized payload");
        require(s.barrier()==Code::ok,"barrier");
        require(s.checkpoint()==Code::ok,"checkpoint");
        auto st=s.stats();
        require(st.journal_bytes==32&&st.checkpoint_bytes==32+2*1180,"checkpoint compression");
        require(st.durable_sequence==2&&st.ordinary_pending==0&&st.critical_pending==0,"durable watermark");
        require(s.put(p,Scope::team,"team",payload(5),1,Tier::critical).code==Code::ok,"post checkpoint update");
        bool busy=false;
        try { MemoryStore second(config(dir)); } catch(const StoreError& e) { busy=e.code()==Code::busy; }
        require(busy,"exclusive writer lock");
    }
    {
        MemoryStore s(config(dir)); Value v;
        require(s.get(p,Scope::actor,"task",v)==Code::not_found,"memory is volatile");
        require(s.get(p,Scope::session,"shared",v)==Code::ok&&number(v)==3&&v.durable,"checkpoint recovery");
        require(s.get(p,Scope::team,"team",v)==Code::ok&&number(v)==5&&v.version==2&&v.durable,"journal replay");
        require(s.stats().durable_sequence==3,"sequence recovered");
    }
    {
        auto c=config(fresh(base)); c.max_entries=1; MemoryStore s(c);
        require(s.put(p,Scope::actor,"one",{},0,Tier::memory).code==Code::ok,"bounded first entry");
        require(s.put(p,Scope::actor,"two",{},0,Tier::memory).code==Code::capacity,"bounded key space");
    }
    {
        auto c=config(fresh(base)); c.journal_bytes_max=32+1180; MemoryStore s(c);
        require(s.put(p,Scope::actor,"one",payload(1),0,Tier::critical).code==Code::ok,"journal limit first");
        require(s.put(p,Scope::actor,"one",payload(2),1,Tier::critical).code==Code::capacity,"journal full explicit");
        require(s.checkpoint()==Code::ok,"full log checkpoint");
        require(s.put(p,Scope::actor,"one",payload(2),1,Tier::critical).code==Code::ok,"capacity reclaimed");
    }
    {
        std::mutex m; std::condition_variable cv; bool entered=false,release=false;
        auto c=config(fresh(base)); c.event_capacity=2; c.batch_max=1;
        c.fault=[&](const char* stage) {
            if(std::strcmp(stage,"write")) return true;
            std::unique_lock<std::mutex> lock(m); entered=true; cv.notify_all(); cv.wait(lock,[&] { return release; }); return true;
        };
        MemoryStore s(c);
        require(s.put(p,Scope::actor,"async",payload(1),0,Tier::ordinary).code==Code::ok,"first queued");
        { std::unique_lock<std::mutex> lock(m); cv.wait(lock,[&] { return entered; }); }
        require(s.put(p,Scope::actor,"async",payload(2),1,Tier::ordinary).code==Code::ok,"second queued");
        require(s.put(p,Scope::actor,"async",payload(3),2,Tier::ordinary).code==Code::backpressure,"inflight included in bound");
        require(s.put(p,Scope::actor,"fast",payload(9),0,Tier::memory).code==Code::ok,"memory independent from disk I/O");
        Value v; require(s.get(p,Scope::actor,"fast",v)==Code::ok&&number(v)==9,"read independent from disk I/O");
        { std::lock_guard<std::mutex> lock(m); release=true; cv.notify_all(); }
        require(s.barrier()==Code::ok,"queue drains");
        require(s.stats().ordinary_peak==2,"queue peak");
    }
    {
        std::mutex m; std::condition_variable cv; bool entered=false,release=false;
        auto c=config(fresh(base)); c.critical_capacity=2; c.batch_max=1;
        c.fault=[&](const char* stage) {
            if(std::strcmp(stage,"write")) return true;
            std::unique_lock<std::mutex> lock(m); entered=true; cv.notify_all(); cv.wait(lock,[&] { return release; }); return true;
        };
        MemoryStore s(c); WriteResult first,second;
        std::thread a([&] { first=s.put(p,Scope::actor,"critical-a",payload(1),0,Tier::critical); });
        { std::unique_lock<std::mutex> lock(m); cv.wait(lock,[&] { return entered; }); }
        std::thread b([&] { second=s.put(p,Scope::actor,"critical-b",payload(2),0,Tier::critical); });
        while(s.stats().critical_pending<2) std::this_thread::yield();
        const auto third=s.put(p,Scope::actor,"critical-c",payload(3),0,Tier::critical);
        { std::lock_guard<std::mutex> lock(m); release=true; cv.notify_all(); }
        a.join(); b.join();
        require(third.code==Code::backpressure,"critical queue bound includes in-flight");
        require(first.code==Code::ok&&second.code==Code::ok,"bounded critical queue confirms accepted writes");
        require(s.stats().critical_peak==2,"critical queue measured peak");
    }
    {
        auto c=config(fresh(base)); c.fault=[](const char* stage) { return std::strcmp(stage,"flush")!=0; }; MemoryStore s(c);
        require(s.put(p,Scope::actor,"critical",payload(1),0,Tier::critical).code==Code::io_error,"failed flush cannot acknowledge");
        Value v; require(s.get(p,Scope::actor,"critical",v)==Code::ok&&!v.durable,"unconfirmed visible");
        require(s.put(p,Scope::actor,"ordinary",payload(1),0,Tier::ordinary).code==Code::io_error,"persistence fail stop");
        require(s.put(p,Scope::actor,"memory",{},0,Tier::memory).code==Code::ok,"memory survives storage failure");
    }
    std::cout<<"{\"status\":\"passed\",\"checks\":"<<checks<<"}\n";
}
void array(const std::vector<std::uint64_t>& v) { std::cout<<'['; bool first=true; for(auto n:v) { if(!first) std::cout<<','; first=false; std::cout<<n; } std::cout<<']'; }
void contention(const std::filesystem::path& base,unsigned agents,unsigned sessions,Tier tier) {
    const auto dir=fresh(base); auto store=std::make_unique<MemoryStore>(config(dir)); auto& s=*store;
    std::atomic<unsigned> ready{0}; std::atomic<bool> go{false};
    std::vector<std::thread> threads; std::vector<std::uint64_t> successes(agents),conflicts(agents),backpressure(agents),waits(agents),elapsed(agents);
    std::vector<std::vector<std::uint64_t>> reads(agents),writes(agents),locks(agents);
    const auto wall_start=Clock::now();
    for(unsigned i=0;i<agents;++i) threads.emplace_back([&,i] {
        ++ready; while(!go) std::this_thread::yield(); const auto start=Clock::now();
        for(unsigned n=0;n<200;++n) {
            for(;;) {
                Value v; const auto p=principal(i+1,(i+n)%sessions+1); const auto read_start=Clock::now(); auto rc=s.get(p,Scope::session,"counter",v);
                reads[i].push_back(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-read_start).count()));
                if(rc!=Code::ok&&rc!=Code::not_found) throw std::runtime_error("contention read");
                const auto write_start=Clock::now(); auto out=s.put(p,Scope::session,"counter",payload(number(v)+1),v.version,tier);
                writes[i].push_back(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-write_start).count())); locks[i].push_back(out.lock_wait_ns);
                waits[i]+=out.lock_wait_ns;
                if(out.code==Code::ok) { ++successes[i]; break; }
                if(out.code==Code::backpressure) { ++backpressure[i]; std::this_thread::yield(); continue; }
                if(out.code!=Code::conflict) throw std::runtime_error("contention write");
                ++conflicts[i];
            }
        }
        elapsed[i]=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
    });
    while(ready!=agents) std::this_thread::yield();
    go=true;
    for(auto& t:threads) t.join();
    require(s.barrier()==Code::ok,"contention durable barrier");
    const auto wall_ns=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-wall_start).count());
    std::uint64_t total=0;
    for(unsigned i=0;i<sessions;++i) { Value v; require(s.get(principal(1,i+1),Scope::session,"counter",v)==Code::ok,"all configured sessions active"); total+=number(v); }
    require(total==std::uint64_t(agents)*200,"no lost CAS updates");
    const auto st=s.stats(); const auto persistence=s.drain_persistence_samples();
    store.reset(); const auto recovery_start=Clock::now(); MemoryStore restored(config(dir));
    const auto recovery_ns=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-recovery_start).count());
    std::vector<std::uint64_t> restored_reads;
    std::uint64_t recovered_total=0;
    for(unsigned i=0;i<sessions;++i) {
        Value v; const auto read_start=Clock::now(); const auto rc=restored.get(principal(1,i+1),Scope::session,"counter",v);
        restored_reads.push_back(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-read_start).count()));
        require(rc==(tier==Tier::memory?Code::not_found:Code::ok),"memory versus persistent restoration"); recovered_total+=number(v);
    }
    require(recovered_total==(tier==Tier::memory?0:total),"all persistent CAS updates recovered");
    std::cout<<"{\"status\":\"passed\",\"agents\":"<<agents<<",\"sessions\":"<<sessions<<",\"tier\":"<<unsigned(tier)<<",\"wall_ns\":"<<wall_ns<<",\"recovery_ns\":"<<recovery_ns<<",\"ordinary_peak\":"<<st.ordinary_peak<<",\"critical_peak\":"<<st.critical_peak<<",\"recovered_total\":"<<recovered_total<<",\"successes\":"; array(successes);
    std::cout<<",\"conflicts\":"; array(conflicts); std::cout<<",\"backpressure\":"; array(backpressure); std::cout<<",\"lock_wait_ns_total_by_thread\":"; array(waits); std::cout<<",\"elapsed_ns_by_thread\":"; array(elapsed);
    const auto emit_flat=[](const char* name,const std::vector<std::vector<std::uint64_t>>& input) {
        std::vector<std::uint64_t> flat; for(const auto& values:input) flat.insert(flat.end(),values.begin(),values.end());
        std::cout<<",\""<<name<<"\":"; array(flat);
    };
    emit_flat("read_ns",reads); emit_flat("write_ns",writes); emit_flat("lock_wait_ns",locks);
    std::cout<<",\"persistence_ns\":"; array(persistence); std::cout<<",\"restored_lookup_ns\":"; array(restored_reads); std::cout<<"}\n";
}
void server(const std::filesystem::path& dir,const std::string& mode) {
    auto c=config(dir);
    if(!mode.empty()) c.fault=[&](const char* stage) {
        if(mode==std::string("fail:")+stage) return false;
        if(mode==std::string("hold:")+stage) {
            std::cout<<"{\"stage\":\""<<stage<<"\"}"<<std::endl;
            std::this_thread::sleep_for(std::chrono::seconds(30)); return false;
        }
        if(mode==std::string("delay:")+stage) std::this_thread::sleep_for(std::chrono::milliseconds(150));
        return true;
    };
    try {
        MemoryStore s(c); std::cout<<"{\"opened\":true}"<<std::endl;
        std::string line;
        while(std::getline(std::cin,line)) {
            std::istringstream in(line); std::string op; in>>op;
            if(op=="put") {
                std::uint64_t n=0; unsigned tier=2; in>>n>>tier;
                Value v; s.get(principal(),Scope::actor,"counter",v);
                auto r=s.put(principal(),Scope::actor,"counter",payload(n),v.version,static_cast<Tier>(tier));
                std::cout<<"{\"code\":"<<unsigned(r.code)<<",\"version\":"<<r.version<<",\"sequence\":"<<r.sequence<<",\"value\":"<<n<<"}"<<std::endl;
            } else if(op=="get") {
                Value v; auto rc=s.get(principal(),Scope::actor,"counter",v); auto st=s.stats();
                std::cout<<"{\"code\":"<<unsigned(rc)<<",\"version\":"<<v.version<<",\"sequence\":"<<v.sequence<<",\"value\":"<<number(v)<<",\"durable\":"<<(v.durable?"true":"false")<<",\"health\":"<<unsigned(st.health)<<",\"watermark\":"<<st.durable_sequence<<"}"<<std::endl;
            } else if(op=="checkpoint") {
                auto rc=s.checkpoint(); auto st=s.stats();
                std::cout<<"{\"code\":"<<unsigned(rc)<<",\"journal_bytes\":"<<st.journal_bytes<<",\"checkpoint_bytes\":"<<st.checkpoint_bytes<<"}"<<std::endl;
            } else if(op=="barrier") std::cout<<"{\"code\":"<<unsigned(s.barrier())<<"}"<<std::endl;
            else if(op=="exit") break;
        }
    } catch(const StoreError& e) { std::cout<<"{\"opened\":false,\"code\":"<<unsigned(e.code())<<"}"<<std::endl; }
}
void load(const std::filesystem::path& base,unsigned seconds) {
    MemoryStore s(config(fresh(base)));
    std::vector<std::uint64_t> ordinary_ns,critical_ns,lock_ns;
    std::vector<std::uint64_t> versions(16,0); std::uint64_t critical_version=0;
    std::atomic<std::uint64_t> failed{0}; std::uint64_t ordinary_count=0,critical_count=0;
    std::array<std::atomic<std::uint64_t>,11> failure_codes{};
    auto phase=[&](unsigned duration,bool record) {
        const auto start=Clock::now()+std::chrono::milliseconds(20);
        std::thread critical([&] {
            for(unsigned i=0;i<duration*100;++i) {
                std::this_thread::sleep_until(start+std::chrono::milliseconds(i*10)); const auto t=Clock::now();
                auto r=s.put(principal(999,99),Scope::actor,"critical",payload(i),critical_version,Tier::critical);
                if(r.code==Code::ok) { critical_version=r.version; if(record) ++critical_count; } else { ++failed; ++failure_codes[static_cast<unsigned>(r.code)]; }
                if(record) critical_ns.push_back(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-t).count()));
            }
        });
        for(unsigned i=0;i<duration*10000;++i) {
            // Ten 1KiB events per millisecond; no buffered-write timing claim.
            std::this_thread::sleep_until(start+std::chrono::milliseconds(i/10)); const auto t=Clock::now(); const auto a=i%16;
            auto r=s.put(principal(a+1,a%4+1),Scope::actor,"ordinary",payload(i),versions[a],Tier::ordinary);
            if(r.code==Code::ok) { versions[a]=r.version; if(record) ++ordinary_count; } else { ++failed; ++failure_codes[static_cast<unsigned>(r.code)]; }
            if(record) { ordinary_ns.push_back(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-t).count())); lock_ns.push_back(r.lock_wait_ns); }
        }
        critical.join(); const auto rc=s.barrier();
        if(rc!=Code::ok) {
            const auto st=s.stats();
            std::cerr<<"load barrier code="<<unsigned(rc)<<" health="<<unsigned(st.health)<<" accepted="<<st.accepted<<" durable="<<st.durable_sequence<<" last="<<st.last_sequence<<" ordinary_pending="<<st.ordinary_pending<<" critical_pending="<<st.critical_pending<<" max_persist_ns="<<st.max_persist_ns<<" oldest_pending_ns="<<st.oldest_pending_ns<<" journal_bytes="<<st.journal_bytes<<" failures_by_code=";
            for(const auto& n:failure_codes) std::cerr<<n.load()<<',';
            std::cerr<<'\n';
        }
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
    };
    phase(2,false);
    if(s.stats().health!=Code::ok||failed) throw std::runtime_error("load warmup failed; see state diagnostics");
    require(s.checkpoint()==Code::ok,"warmup checkpoint"); s.drain_persistence_samples();
    const auto elapsed=phase(seconds,true); const auto st=s.stats(); const auto persist=s.drain_persistence_samples();
    std::cout<<"{\"status\":\""<<(failed==0?"passed":"failed")<<"\",\"event_bytes\":1024,\"ordinary_count\":"<<ordinary_count<<",\"critical_count\":"<<critical_count<<",\"failed\":"<<failed<<",\"dropped\":0,\"elapsed_ns\":"<<elapsed<<",\"ordinary_peak\":"<<st.ordinary_peak<<",\"critical_peak\":"<<st.critical_peak<<",\"health\":"<<unsigned(st.health)<<",\"watermark\":"<<st.durable_sequence<<",\"last_sequence\":"<<st.last_sequence<<",\"max_persist_ns\":"<<st.max_persist_ns<<",\"journal_bytes\":"<<st.journal_bytes<<",\"ordinary_call_ns\":";
    array(ordinary_ns); std::cout<<",\"critical_call_ns\":"; array(critical_ns); std::cout<<",\"ordinary_lock_wait_ns\":"; array(lock_ns); std::cout<<",\"persistence_ns\":"; array(persist); std::cout<<"}\n";
}
}
int main(int argc,char** argv) {
    try {
        if(argc<3) return 2;
        const std::string mode=argv[1]; const std::filesystem::path path=argv[2];
        if(mode=="unit") unit(path);
        else if(mode=="server") server(path,argc>3?argv[3]:"");
        else if(mode=="contention"&&argc==6) contention(path,static_cast<unsigned>(std::stoul(argv[3])),static_cast<unsigned>(std::stoul(argv[4])),static_cast<Tier>(std::stoul(argv[5])));
        else if(mode=="load"&&argc==4) load(path,static_cast<unsigned>(std::stoul(argv[3])));
        else return 2;
        return 0;
    } catch(const StoreError& e) { std::cerr<<"storage open code "<<unsigned(e.code())<<'\n'; return 1; }
    catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
