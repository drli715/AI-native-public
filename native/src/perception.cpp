#include "perception.hpp"
#include "lifecycle.hpp"
#include "handles.hpp"
#include "native_agent/contracts.hpp"
#include <algorithm>
#include <cstring>
namespace native_agent::detail {
namespace {
bool identity_equal(const na_identity& a,const na_identity& b) {
    return a.host_id==b.host_id&&a.instance_id==b.instance_id&&a.world_generation==b.world_generation&&a.session_id==b.session_id&&a.agent_id==b.agent_id;
}
#ifdef NA_WITH_VISION
std::uint64_t difference(std::uint64_t a,std::uint64_t b) { return a>b?a-b:b-a; }
#endif
}
Perception::Perception(const na_perception_config& c,std::uint32_t agents):config_(c) { streams_.reserve(agents); }
bool Perception::busy() const { for(const auto& l:leases_) if(l.id) return true; return budget_->readers.load()!=0; }
void Perception::prune(Lifecycle& life) {
    for(std::size_t i=0;i<streams_.size();) {
        na_agent_info info{};
        if(life.agent_info(streams_[i].agent,info)) { streams_[i]=streams_.back(); streams_.pop_back(); }
        else ++i;
    }
}
na_status Perception::prepare(const na_perception_frame& f,const na_agent_info& a,std::uint64_t age,na_perception_frame& out) {
    if(f.struct_size<sizeof(f)||f.kind<1||f.kind>3||!f.sequence||!f.permissions||(f.permissions&~15u)||f.event_count>8||f.reserved0||f.reserved1||!f.source[0]||!std::memchr(f.source,0,sizeof(f.source))) return NA_INVALID_ARGUMENT;
    if(!identity_equal(f.observation.identity,a.identity)) return NA_STALE_WORLD;
    if((f.permissions&~a.permissions)||f.observation.permissions!=f.permissions) return NA_PERMISSION_DENIED;
    if(config_.max_age_ns>age) return NA_INVALID_ARGUMENT;
    const auto now=monotonic_time_ns();
    if(!f.sampled_monotonic_ns||f.sampled_monotonic_ns>now) return NA_INVALID_ARGUMENT;
    if(now-f.sampled_monotonic_ns>config_.max_age_ns) return NA_STALE_OBSERVATION;
    if(a.paused) return NA_PAUSED;
    if(!a.owner_thread) return NA_WRONG_THREAD;
    Stream* stream=nullptr;
    for(auto& s:streams_) if(s.agent==a.agent) stream=&s;
    if(stream&&f.sequence<=stream->sequence) return NA_STALE_OBSERVATION;
    if(!stream&&streams_.size()==streams_.capacity()) return NA_BACKPRESSURE;
    if(budget_->payloads.load()>=static_cast<std::uint64_t>(config_.frames)+config_.leases) return NA_BACKPRESSURE;
    unsigned count=0,total=0;
    for(const auto& slot:frames_) if(slot.id) { ++total; if(slot.data->frame.observation.identity.agent_id==a.agent) ++count; }
    if(total>=config_.frames||count>=config_.per_agent_frames) return NA_BACKPRESSURE;
    out=f;
    if(f.kind==NA_SEMANTIC_FRAME) {
        if(f.base_sequence||f.previous_event_sequence||f.event_count||f.sampled_monotonic_ns!=f.observation.sampled_monotonic_ns) return NA_INVALID_ARGUMENT;
    } else {
        if(!stream||!stream->baseline.sequence||stream->baseline.sequence!=a.observation_sequence||f.base_sequence!=a.observation_sequence||f.observation.sequence!=a.observation_sequence) return NA_STALE_OBSERVATION;
        if(now-stream->baseline.sampled_monotonic_ns>config_.max_age_ns) return NA_STALE_OBSERVATION;
        if(f.permissions!=stream->baseline.permissions) return NA_PERMISSION_DENIED;
        out.observation=stream->baseline;
        if(f.kind==NA_IMAGE_FRAME) {
#ifndef NA_WITH_VISION
            return NA_UNSUPPORTED;
#else
            if(!config_.enable_images) return NA_UNSUPPORTED;
            if(f.event_count||f.previous_event_sequence||f.pixel_format<1||f.pixel_format>3||!f.width||!f.height||f.width>2048||f.height>2048||f.transfer>NA_D3D11_READBACK) return NA_INVALID_ARGUMENT;
            const std::uint64_t channels=f.pixel_format==NA_GRAY8?1:(f.pixel_format==NA_RGB8?3:4);
            if(f.row_stride!=f.width*channels||static_cast<std::uint64_t>(f.row_stride)*f.height!=f.image_bytes||f.image_bytes>config_.max_image_bytes) return NA_INVALID_ARGUMENT;
            if(f.transfer==NA_CPU_IMAGE&&f.gpu_readback_ns) return NA_INVALID_ARGUMENT;
            if(f.transfer==NA_D3D11_READBACK&&!f.gpu_readback_ns) return NA_INVALID_ARGUMENT;
            if(difference(f.sampled_monotonic_ns,stream->baseline.sampled_monotonic_ns)>config_.max_alignment_skew_ns) return NA_STALE_OBSERVATION;
            if(budget_->bytes.load()+f.image_bytes>config_.total_image_bytes) return NA_BACKPRESSURE;
#endif
        } else {
            if(!f.event_count) return NA_INVALID_ARGUMENT;
            if(f.previous_event_sequence!=stream->event_sequence) return NA_CONFLICT;
            if(f.sampled_monotonic_ns<stream->baseline.sampled_monotonic_ns) return NA_STALE_OBSERVATION;
        }
    }
    if(f.kind!=NA_IMAGE_FRAME&&(f.pixel_format||f.width||f.height||f.row_stride||f.image_bytes||f.transfer||f.gpu_readback_ns)) return NA_INVALID_ARGUMENT;
    return NA_OK;
}
na_status Perception::publish(const na_perception_frame& f,const std::uint8_t* pixels,std::uint32_t size,na_handle& id,Lifecycle& life) {
    if(size!=f.image_bytes||(size&&!pixels)) return NA_INVALID_ARGUMENT;
    auto data=std::make_shared<Data>(); data->frame=f;
    const auto begin=monotonic_time_ns();
    if(size) data->pixels.assign(pixels,pixels+size);
    const auto elapsed=monotonic_time_ns()-begin;
    auto stream=std::find_if(streams_.begin(),streams_.end(),[&](const auto& s){ return s.agent==f.observation.identity.agent_id; });
    // All allocations precede the authoritative semantic update.
    const auto handle=new_handle(HandleKind::perception_frame);
    if(f.kind==NA_SEMANTIC_FRAME) { const auto rc=life.observe(f.observation.identity.agent_id,f.observation); if(rc) return rc; }
    if(stream==streams_.end()) { streams_.push_back({}); stream=streams_.end()-1; stream->agent=f.observation.identity.agent_id; }
    stream->sequence=f.sequence;
    if(f.kind==NA_SEMANTIC_FRAME) { stream->baseline=f.observation; stream->event_sequence=0; }
    if(f.kind==NA_EVENT_FRAME) stream->event_sequence=f.sequence;
    data->budget=budget_; budget_->bytes.fetch_add(size); budget_->payloads.fetch_add(1);
    metrics_.peak_image_bytes=std::max(metrics_.peak_image_bytes,budget_->bytes.load());
    if(size) { record_copy(size,elapsed); if(f.transfer==NA_D3D11_READBACK) { ++metrics_.gpu_readback_count; metrics_.gpu_readback_ns+=f.gpu_readback_ns; } }
    for(auto& slot:frames_) if(!slot.id) { slot.id=handle; slot.data=std::move(data); id=handle; ++metrics_.published; return NA_OK; }
    return NA_INTERNAL_ERROR;
}
na_status Perception::current(const Data& d,const na_agent_info& a) const {
    const auto& f=d.frame;
    if(!identity_equal(f.observation.identity,a.identity)) return NA_STALE_WORLD;
    if(f.permissions&~a.permissions) return NA_PERMISSION_DENIED;
    if(a.paused) return NA_PAUSED;
    if(a.observation_sequence!=f.observation.sequence) return NA_STALE_OBSERVATION;
    const auto now=monotonic_time_ns();
    if(now-f.sampled_monotonic_ns>config_.max_age_ns||now-f.observation.sampled_monotonic_ns>config_.max_age_ns) return NA_STALE_OBSERVATION;
    return NA_OK;
}
na_status Perception::acquire(na_handle agent,na_handle frame,const na_agent_info& a,na_perception_view& out) {
    for(auto& f:frames_) if(f.id==frame&&frame) {
        if(f.data->frame.observation.identity.agent_id!=agent) return NA_PERMISSION_DENIED;
        const auto rc=current(*f.data,a); if(rc) return rc;
        unsigned count=0; for(const auto& l:leases_) if(l.id) ++count;
        if(count>=config_.leases) return NA_BACKPRESSURE;
        for(auto& l:leases_) if(!l.id) { l.id=new_handle(HandleKind::perception_lease); l.frame=frame; l.started=monotonic_time_ns(); l.data=f.data; out.frame=frame; out.lease=l.id; out.data=f.data->frame; return NA_OK; }
    }
    return NA_INVALID_HANDLE;
}
bool Perception::leased(na_handle id,na_handle& agent) const { for(const auto& l:leases_) if(l.id==id&&id) { agent=l.data->frame.observation.identity.agent_id; return true; } return false; }
na_status Perception::read(na_handle id,std::shared_ptr<Data>& out) { for(const auto& l:leases_) if(l.id==id&&id) { out=l.data; return NA_OK; } return NA_INVALID_HANDLE; }
na_status Perception::complete(na_handle id,const na_agent_info* a,const na_perception_output* input,na_perception_completion& out) {
    for(auto& l:leases_) if(l.id==id&&id) {
        out.frame=l.frame; out.processing_ns=monotonic_time_ns()-l.started;
        auto rc=a?current(*l.data,*a):static_cast<na_status>(NA_INVALID_HANDLE);
        if(!rc) {
            if(!input) rc=NA_OPERATION_CANCELLED;
            else if(input->struct_size<sizeof(*input)||input->state_count>8) rc=NA_INVALID_ARGUMENT;
            else {
                auto o=l.data->frame.observation; o.state_count=input->state_count;
                std::memset(o.state,0,sizeof(o.state)); std::copy_n(input->state,input->state_count,o.state);
                na_validation_context c{}; c.struct_size=sizeof(c); c.identity=a->identity; c.agent_alive=1; c.granted_permissions=l.data->frame.permissions; c.host_tick=o.host_tick; c.simulation_ns=o.simulation_ns; c.now_monotonic_ns=monotonic_time_ns(); c.observation_sequence=o.sequence;
                // Model output cannot invent entity visibility. Typed entity output
                // is restricted to entities in this immutable host snapshot.
                c.live_entities[c.live_entity_count++]=a->entity_id;
                for(unsigned i=0;i<l.data->frame.observation.state_count;++i) if(l.data->frame.observation.state[i].value.kind==NA_ENTITY) c.live_entities[c.live_entity_count++]=l.data->frame.observation.state[i].value.entity;
                rc=static_cast<na_status>(validate_observation(o,c,config_.max_age_ns));
                if(!rc) out.observation=o;
            }
        }
        out.result_status=rc;
        ++metrics_.completed; if(rc) ++metrics_.failed;
        metrics_.perception_ns+=out.processing_ns; metrics_.max_perception_ns=std::max(metrics_.max_perception_ns,out.processing_ns);
        l={}; return rc;
    }
    return NA_INVALID_HANDLE;
}
na_status Perception::release(na_handle id) { for(auto& f:frames_) if(f.id==id&&id) { f={}; return NA_OK; } return NA_INVALID_HANDLE; }
void Perception::record_copy(std::uint32_t size,std::uint64_t ns) { metrics_.copy_bytes+=size; metrics_.copy_ns+=ns; }
void Perception::stats(na_perception_stats& out) const {
    out=metrics_; out.struct_size=sizeof(out); out.images_enabled=config_.enable_images; out.live_image_bytes=budget_->bytes.load();
    for(const auto& f:frames_) if(f.id) ++out.frames;
    for(const auto& l:leases_) if(l.id) ++out.leases;
    out.reserved_bytes=sizeof(*this)+sizeof(Budget)+streams_.capacity()*sizeof(Stream)+budget_->payloads.load()*sizeof(Data)+out.live_image_bytes;
}
}
