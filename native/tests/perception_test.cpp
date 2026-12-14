#include "perception.hpp"
#include "lifecycle_fixture.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
using namespace native_agent_c;
namespace {
unsigned checks=0;
void require(bool ok,const char* message) { ++checks; if(!ok) throw std::runtime_error(message); }
std::uint64_t now() { std::uint64_t n=0; check(na_monotonic_ns(&n)); return n; }
struct Fixture {
    Runtime runtime{64}; Lifecycle life{runtime}; Perception p{runtime}; na_handle host=0,session=0,agent=0; std::uint64_t sequence=0,event_sequence=0;
    na_observation baseline{};
    explicit Fixture(bool images=true,unsigned frames=32,unsigned leases=32,unsigned budget=8388608) {
        auto c=lifecycle_config(); c.manifest.max_observation_age_ns=60000000000ULL;
        host=life.attach(c); session=life.session(host,{sizeof(na_session_config),2,1,0,1}); agent=life.bind(session,{sizeof(na_agent_binding),1,101,1});
        auto config=p.defaults(images); config.frames=frames; config.leases=leases; config.per_agent_frames=std::min(4u,frames); config.total_image_bytes=budget; config.max_image_bytes=std::min(4194304u,budget); config.max_age_ns=60000000000ULL;
        p.open(host,config);
    }
    na_perception_frame semantic() {
        na_perception_frame f{}; f.struct_size=sizeof(f); f.kind=1; f.permissions=1; f.sequence=++sequence; f.observation=lifecycle_observation(runtime.handle(),agent,f.sequence,102); f.sampled_monotonic_ns=f.observation.sampled_monotonic_ns;
        std::strcpy(f.source,"native-host"); baseline=f.observation; return f;
    }
    na_perception_frame image(unsigned width=4,unsigned height=4,unsigned format=3) {
        na_perception_frame f{}; f.struct_size=sizeof(f); f.kind=2; f.permissions=1; f.sequence=++sequence; f.observation=baseline; f.base_sequence=baseline.sequence; f.sampled_monotonic_ns=baseline.sampled_monotonic_ns;
        f.pixel_format=format; f.width=width; f.height=height; f.row_stride=width*(format==1?1u:(format==2?3u:4u)); f.image_bytes=f.row_stride*height;
        std::strcpy(f.source,"camera"); return f;
    }
    na_perception_frame events() {
        auto f=image(); f.kind=3; f.pixel_format=f.width=f.height=f.row_stride=f.image_bytes=0; f.event_count=1; f.previous_event_sequence=event_sequence;
        f.events[0].value.kind=NA_INT; f.events[0].value.integer=55; std::strcpy(f.events[0].name,"score_delta"); std::strcpy(f.source,"event-stream"); return f;
    }
    na_status publish(const na_perception_frame& f,const std::vector<std::uint8_t>& pixels={}) { na_handle id=99; return na_perception_publish(runtime.handle(),agent,&f,pixels.data(),static_cast<std::uint32_t>(pixels.size()),&id); }
    void event(unsigned type,unsigned world=3) { life.event(host,lifecycle_event(type,++event_sequence,world)); }
};
void semantic_and_events() {
    Fixture f(false); auto semantic=f.semantic(); auto id=f.p.publish(f.agent,semantic); auto v=f.p.acquire(f.agent,id);
    require(v.data.observation.sequence==semantic.observation.sequence&&v.data.observation.identity.agent_id==f.agent&&v.data.permissions==1,"immutable semantic identity and permissions");
    require((id>>56)==10&&(v.lease>>56)==11,"nonreused typed frame and consumer handles");
    auto image=f.image(); require(f.publish(image,std::vector<std::uint8_t>(64))==NA_UNSUPPORTED,"semantic mode image unsupported");
    require(na_runtime_destroy(f.runtime.handle())==NA_BUSY&&na_perception_close(f.runtime.handle(),f.host)==NA_BUSY,"consumer pins close and runtime");
    f.p.release(id); require(f.p.stats(f.host).frames==0&&f.p.stats(f.host).leases==1,"frame release retains lease");
    na_perception_output output{}; output.struct_size=sizeof(output); output.state_count=1; std::strcpy(output.state[0].name,"derived"); output.state[0].value.kind=NA_BOOL; output.state[0].value.integer=1;
    na_perception_completion done{}; require(f.p.complete(v.lease,&output,done)==NA_OK&&done.observation.state[0].value.integer==1,"consumer result accepted");
    require(f.life.agent_info(f.agent).observation_sequence==semantic.observation.sequence,"derived result never becomes host truth");
    require(f.p.complete(v.lease,&output,done)==NA_INVALID_HANDLE,"completed lease cannot repeat");
    auto event=f.events(); auto eid=f.p.publish(f.agent,event); auto ev=f.p.acquire(f.agent,eid);
    require(ev.data.events[0].value.integer==55&&ev.data.base_sequence==semantic.observation.sequence,"event preserves typed payload and baseline");
    f.p.complete(ev.lease,nullptr,done); f.p.release(eid);
    auto duplicate=event; duplicate.sequence=++f.sequence; require(f.publish(duplicate)==NA_CONFLICT,"event gap cannot silently skip predecessor");
    duplicate.previous_event_sequence=event.sequence; auto next=f.p.publish(f.agent,duplicate); f.p.release(next);
    auto bad=f.semantic(); bad.observation.permissions=5; bad.permissions=5; require(f.publish(bad)==NA_PERMISSION_DENIED,"QA data cannot upgrade player frame");
    bad=f.semantic(); ++bad.observation.identity.world_generation; require(f.publish(bad)==NA_STALE_WORLD,"world mismatch rejected");
    bad=f.semantic(); bad.sampled_monotonic_ns=now()+60000000000ULL; bad.observation.sampled_monotonic_ns=bad.sampled_monotonic_ns; require(f.publish(bad)==NA_INVALID_ARGUMENT,"future sample rejected");
    bad=f.semantic(); bad.sampled_monotonic_ns=1; bad.observation.sampled_monotonic_ns=1; require(f.publish(bad)==NA_STALE_OBSERVATION,"expired sample rejected");
    bad=f.semantic(); bad.observation.state[0].name[0]=0; bad.observation.state[0].value.kind=NA_INT; bad.observation.state_count=1; require(f.publish(bad)==NA_INVALID_ARGUMENT,"bad semantic names rejected");
    bad=f.semantic(); std::memset(bad.source,'x',sizeof(bad.source)); require(f.publish(bad)==NA_INVALID_ARGUMENT,"unterminated source rejected");
    semantic=f.semantic(); id=f.p.publish(f.agent,semantic); v=f.p.acquire(f.agent,id); f.p.release(id);
    auto newer=f.semantic(); id=f.p.publish(f.agent,newer); require(f.p.complete(v.lease,&output,done)==NA_STALE_OBSERVATION&&!done.observation.state_count,"late perception cannot replace newer baseline"); f.p.release(id);
    auto stats=f.p.stats(f.host); require(!stats.frames&&!stats.leases&&!stats.live_image_bytes&&stats.completed==3&&stats.failed==2,"semantic metrics and resource drain");
    f.p.close(f.host);
}
void images() {
#ifdef NA_TEST_VISION
    Fixture f; auto sid=f.p.publish(f.agent,f.semantic());
    for(unsigned format=1;format<=3;++format) {
        auto image=f.image(4,4,format); std::vector<std::uint8_t> bytes(image.image_bytes);
        for(unsigned i=0;i<bytes.size();++i) bytes[i]=static_cast<std::uint8_t>(i+format);
        const auto expected=bytes; const auto id=f.p.publish(f.agent,image,bytes.data(),image.image_bytes); std::fill(bytes.begin(),bytes.end(),std::uint8_t{0});
        auto view=f.p.acquire(f.agent,id); f.p.release(id);
        require(f.p.read(view.lease,0,image.image_bytes)==expected,"owned RGB/RGBA/gray pixels survive caller and frame release");
        std::uint8_t buffer[8]{}; std::uint32_t copied=99;
        require(na_perception_read(f.runtime.handle(),view.lease,image.image_bytes,buffer,1,&copied)==NA_INVALID_ARGUMENT&&!copied,"bounded read does not overrun");
        require(na_perception_read(f.runtime.handle(),view.lease,UINT32_MAX,buffer,1,&copied)==NA_INVALID_ARGUMENT,"overflow offset rejected");
        require(na_perception_read(f.runtime.handle(),view.lease,0,nullptr,1,&copied)==NA_INVALID_ARGUMENT,"null copy buffer rejected");
        na_perception_output out{}; out.struct_size=sizeof(out); na_perception_completion done{};
        require(f.p.complete(view.lease,&out,done)==NA_OK&&done.processing_ns>0,"image consumer completion timing");
    }
    auto bad=f.image(); bad.row_stride=1; require(f.publish(bad,std::vector<std::uint8_t>(64))==NA_INVALID_ARGUMENT,"inconsistent row stride");
    bad=f.image(); bad.width=UINT32_MAX; require(f.publish(bad,std::vector<std::uint8_t>(64))==NA_INVALID_ARGUMENT,"dimension overflow rejected");
    bad=f.image(); bad.sampled_monotonic_ns=f.baseline.sampled_monotonic_ns-6000000; require(f.publish(bad,std::vector<std::uint8_t>(64))==NA_STALE_OBSERVATION,"unaligned image rejected");
    bad=f.image(); bad.base_sequence=999; require(f.publish(bad,std::vector<std::uint8_t>(64))==NA_STALE_OBSERVATION,"wrong image baseline rejected");
    bad=f.image(); bad.transfer=1; require(f.publish(bad,std::vector<std::uint8_t>(64))==NA_INVALID_ARGUMENT,"GPU readback requires measured duration");
    auto image=f.image(); auto id=f.p.publish(f.agent,image,std::vector<std::uint8_t>(64,42).data(),64); auto view=f.p.acquire(f.agent,id);
    auto other=f.life.bind(f.session,{sizeof(na_agent_binding),1,102,2}); na_perception_view foreign{}; foreign.struct_size=sizeof(foreign);
    require(na_perception_acquire(f.runtime.handle(),other,id,&foreign)==NA_PERMISSION_DENIED,"other role cannot read frame");
    na_status wrong=0; auto next=f.image(); std::thread writer([&]{ wrong=f.publish(next,std::vector<std::uint8_t>(64)); }); writer.join(); require(wrong==NA_WRONG_THREAD,"worker cannot capture engine state");
    f.event(NA_HOST_PAUSE); std::uint8_t b=0; std::uint32_t n=0;
    require(na_perception_read(f.runtime.handle(),view.lease,0,&b,1,&n)==NA_PAUSED,"paused consumer read denied"); f.event(NA_HOST_RESUME);
    f.p.release(id); na_perception_completion done{}; f.p.complete(view.lease,nullptr,done); f.p.release(sid);
    const auto stats=f.p.stats(f.host); require(stats.copy_bytes>=2*(16+48+64)&&stats.copy_ns>0&&stats.perception_ns>0&&!stats.live_image_bytes,"actual CPU copies and consumer time recorded");
    f.p.close(f.host);
#endif
}
void lifetime_and_backpressure() {
    Fixture f(false,2,1); auto id=f.p.publish(f.agent,f.semantic()); auto view=f.p.acquire(f.agent,id);
    na_perception_view other{}; other.struct_size=sizeof(other);
    require(na_perception_acquire(f.runtime.handle(),f.agent,id,&other)==NA_BACKPRESSURE,"consumer lease bound");
    auto event=f.events(); auto eid=f.p.publish(f.agent,event); auto extra=f.events(); extra.previous_event_sequence=event.sequence;
    require(f.publish(extra)==NA_BACKPRESSURE,"frame capacity does not silently overwrite");
    f.p.release(eid); f.p.release(id); f.event(NA_HOST_WORLD_CHANGED,4);
    na_perception_output output{}; output.struct_size=sizeof(output); na_perception_completion done{};
    require(f.p.complete(view.lease,&output,done)==NA_INVALID_HANDLE&&!done.observation.sequence,"world change consumes obsolete perception safely");
    require(!f.p.stats(f.host).leases,"invalid lease acknowledged"); f.p.close(f.host);
    for(unsigned type:{NA_HOST_ENTITY_DESTROYED,NA_HOST_DISCONNECTED}) {
        Fixture g(false); auto frame=g.p.publish(g.agent,g.semantic()); auto v=g.p.acquire(g.agent,frame); g.p.release(frame);
        auto e=lifecycle_event(type,1,3); if(type==NA_HOST_ENTITY_DESTROYED) { e.entity_id=101; e.entity_generation=1; } g.life.event(g.host,e);
        require(g.p.complete(v.lease,&output,done)!=NA_OK&&!done.observation.sequence,"entity destruction or disconnect never accepts old result"); g.p.close(g.host);
    }
#ifdef NA_TEST_VISION
    Fixture g(true,4,32,64); auto semantic=g.p.publish(g.agent,g.semantic()); auto image=g.image(); std::vector<std::uint8_t> pixels(64,7);
    auto frame=g.p.publish(g.agent,image,pixels.data(),64); auto v=g.p.acquire(g.agent,frame); g.p.release(frame);
    require(g.publish(g.image(),pixels)==NA_BACKPRESSURE,"released frame still charged while leased");
    g.p.complete(v.lease,nullptr,done); frame=g.p.publish(g.agent,g.image(),pixels.data(),64); g.p.release(frame); g.p.release(semantic);
    require(!g.p.stats(g.host).live_image_bytes&&g.p.stats(g.host).peak_image_bytes==64,"image budget reclaims only after final reader");
#endif
}
void concurrency() {
#ifdef NA_TEST_VISION
    Fixture f; std::vector<std::uint8_t> pixels(1024*1024,0xa5); std::atomic<unsigned> errors{0};
    for(unsigned round=0;round<100;++round) {
        auto sid=f.p.publish(f.agent,f.semantic()); auto image=f.image(512,512); auto id=f.p.publish(f.agent,image,pixels.data(),static_cast<std::uint32_t>(pixels.size()));
        auto v=f.p.acquire(f.agent,id); std::atomic<bool> started{false};
        std::thread reader([&]{ started=true; for(unsigned k=0;k<16;++k) { std::vector<std::uint8_t> data(pixels.size()); std::uint32_t copied=0;
            const auto rc=na_perception_read(f.runtime.handle(),v.lease,0,data.data(),static_cast<std::uint32_t>(data.size()),&copied);
            if(rc==NA_OK) { if(copied!=pixels.size()||data!=pixels) ++errors; } else if(rc!=NA_INVALID_HANDLE) ++errors;
        } });
        while(!started.load()) std::this_thread::yield();
        f.p.release(id); if(round%2==0) reader.join();
        na_perception_completion done{}; f.p.complete(v.lease,nullptr,done); f.p.release(sid); if(reader.joinable()) reader.join();
        require(!f.p.stats(f.host).live_image_bytes,"async read/release/complete drains live budget");
    }
    require(!errors,"concurrent reader sees complete bytes or invalid handle");
    f.p.close(f.host);
#endif
}
void boundaries() {
    Fixture f(false); auto semantic=f.semantic(); auto id=f.p.publish(f.agent,semantic);
    require(f.publish(semantic)==NA_STALE_OBSERVATION,"duplicate stream sequence rejected");
    std::vector<na_handle> frames{id};
    for(unsigned i=0;i<3;++i) frames.push_back(f.p.publish(f.agent,f.semantic()));
    require(f.publish(f.semantic())==NA_BACKPRESSURE,"four retained frames per Agent");
    for(auto frame:frames) f.p.release(frame);
    auto fresh=f.semantic(); id=f.p.publish(f.agent,fresh); auto v=f.p.acquire(f.agent,id);
    na_perception_output output{}; output.struct_size=sizeof(output); output.state_count=1; std::strcpy(output.state[0].name,"invented"); output.state[0].value.kind=NA_ENTITY; output.state[0].value.entity=999;
    na_perception_completion result{};
    require(f.p.complete(v.lease,&output,result)==NA_INVALID_HANDLE&&!result.observation.sequence,"consumer cannot invent hidden entity");
    require(f.p.complete(v.lease,&output,result)==NA_INVALID_HANDLE,"bad output still consumes lease"); f.p.release(id);
    // A second world remains usable when the first world is invalidated.
    auto hc2=lifecycle_config(11,12,13); hc2.manifest.max_observation_age_ns=60000000000ULL;
    const auto h2=f.life.attach(hc2); const auto s2=f.life.session(h2,{sizeof(na_session_config),2,1,0,2}); const auto a2=f.life.bind(s2,{sizeof(na_agent_binding),1,101,1});
    auto second=fresh; second.sequence=1; second.observation=lifecycle_observation(f.runtime.handle(),a2,1); second.sampled_monotonic_ns=second.observation.sampled_monotonic_ns;
    auto f2=f.p.publish(a2,second); auto v2=f.p.acquire(a2,f2); na_perception_view foreign{}; foreign.struct_size=sizeof(foreign);
    require(na_perception_acquire(f.runtime.handle(),f.agent,f2,&foreign)==NA_PERMISSION_DENIED,"world and session frame isolation");
    f.event(NA_HOST_WORLD_CHANGED,4); output.state_count=0;
    require(f.p.complete(v2.lease,&output,result)==NA_OK&&result.observation.identity.world_generation==13,"other world perception survives switch"); f.p.release(f2); f.p.close(f.host);
    auto c=f.p.defaults(false); c.frames=33; require(na_perception_open(f.runtime.handle(),h2,&c)==NA_INVALID_ARGUMENT,"configuration bound checked");
    c=f.p.defaults(false); c.max_age_ns=2000000; f.p.open(h2,c);
    second.sequence=2; second.observation=lifecycle_observation(f.runtime.handle(),a2,2); second.sampled_monotonic_ns=second.observation.sampled_monotonic_ns; f2=f.p.publish(a2,second); v2=f.p.acquire(a2,f2);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    foreign.struct_size=sizeof(foreign); require(na_perception_acquire(f.runtime.handle(),a2,f2,&foreign)==NA_STALE_OBSERVATION,"expired retained frame recognized");
    require(f.p.complete(v2.lease,&output,result)==NA_STALE_OBSERVATION&&!result.observation.sequence,"expired processing result rejected"); f.p.release(f2); f.p.close(h2);
    // Repeated Agent retirement reuses bounded stream metadata, never handles.
    c=f.p.defaults(false); f.p.open(h2,c);
    auto previous=a2; for(unsigned i=0;i<100;++i) {
        f.life.unbind(previous); auto agent=f.life.bind(s2,{sizeof(na_agent_binding),1,101,1}); require(agent!=previous,"retired Agent handle never reused");
        second.sequence=1; second.observation=lifecycle_observation(f.runtime.handle(),agent,1); second.sampled_monotonic_ns=second.observation.sampled_monotonic_ns; auto frame=f.p.publish(agent,second); f.p.release(frame); previous=agent;
    }
    require(!f.p.stats(h2).frames&&!f.p.stats(h2).leases,"Agent churn drains bounded stream records"); f.p.close(h2);
}
}
int main() {
    try { semantic_and_events(); images(); lifetime_and_backpressure(); concurrency(); boundaries(); std::cout<<"{\"perception_checks\":"<<checks<<",\"status\":\"passed\"}\n"; return 0; }
    catch(const std::exception& e) { std::cerr<<"perception check "<<checks<<": "<<e.what()<<'\n'; return 1; }
}
