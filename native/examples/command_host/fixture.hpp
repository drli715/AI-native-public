#pragma once
#include "adapter.hpp"
#include <array>
#include <chrono>
#include <cstring>
#include <cmath>
#include <limits>
// Stateful protocol fixture only. No rules or names from this file enter the core.
class AdapterFixture {
public:
    explicit AdapterFixture(std::uint64_t world=3,std::uint64_t host=1,std::uint64_t instance=2,std::int64_t initial_value=41):value_(initial_value),world_(world),host_(host),instance_(instance) {}
    na_status exchange(const na_command_packet& p,na_command_reply& reply) {
        reply={}; reply.struct_size=sizeof(reply); reply.state=NA_OUTCOME_UNKNOWN;
        if(p.struct_size<sizeof(p) || p.parameter_count>NA_MAX_PARAMETERS || !p.request_id || std::memchr(p.command,0,NA_NAME_BYTES)==nullptr) return NA_INVALID_ARGUMENT;
        reply.identity=p.identity; reply.identity.host_id=host_; reply.identity.instance_id=instance_; reply.identity.world_generation=world_; reply.request_id=p.request_id; reply.action_id=p.action_id;
        if(p.identity.host_id!=host_ || p.identity.instance_id!=instance_ || p.identity.world_generation!=world_) return NA_STALE_WORLD;
        if(std::strcmp(p.command,"inspect")==0 && p.operation==NA_ADAPTER_OBSERVE) {
            reply.confirmed=1; reply.state=NA_SUCCEEDED; reply.sequence=++sequence_;
            na_monotonic_ns(&reply.sampled_monotonic_ns);
            reply.wall_utc_ms=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
            reply.value_count=4;
            std::strcpy(reply.values[0].name,"counter"); reply.values[0].value.kind=NA_INT; reply.values[0].value.integer=value_;
            std::strcpy(reply.values[1].name,"point"); reply.values[1].value.kind=NA_VECTOR3; reply.values[1].value.vector=point_;
            std::strcpy(reply.values[2].name,"label"); reply.values[2].value.kind=NA_TEXT; std::strcpy(reply.values[2].value.text,label_.data());
            std::strcpy(reply.values[3].name,"private"); reply.values[3].value.kind=NA_INT; reply.values[3].value.integer=999;
            return NA_OK;
        }
        if(std::strcmp(p.command,"lookup")==0 && p.operation==NA_ADAPTER_QUERY) {
            for(const auto& saved:receipts_) if(saved.action_id==p.action_id && p.action_id) { reply.confirmed=1; reply.state=saved.state; return NA_OK; }
            return NA_OK;
        }
        if(std::strcmp(p.command,"apply")==0 && p.operation==NA_ADAPTER_EXECUTE) {
            std::int64_t delta=0; bool found=false;
            auto next_point=point_; auto next_label=label_;
            for(std::uint32_t i=0;i<p.parameter_count;++i) {
                const auto& parameter=p.parameters[i];
                if(std::memchr(parameter.name,0,NA_NAME_BYTES)==nullptr) return NA_INVALID_ARGUMENT;
                if(std::strcmp(parameter.name,"amount")==0 && parameter.value.kind==NA_INT) { delta=parameter.value.integer; found=true; }
                else if(std::strcmp(parameter.name,"point")==0 && parameter.value.kind==NA_VECTOR3 && std::isfinite(parameter.value.vector.x) && std::isfinite(parameter.value.vector.y) && std::isfinite(parameter.value.vector.z)) next_point=parameter.value.vector;
                else if(std::strcmp(parameter.name,"label")==0 && parameter.value.kind==NA_TEXT && std::memchr(parameter.value.text,0,NA_TEXT_BYTES)) std::strcpy(next_label.data(),parameter.value.text);
                else return NA_INVALID_ARGUMENT;
            }
            if(!found || !p.action_id || delta < -10 || delta > 10 || (delta>0 && value_>std::numeric_limits<std::int64_t>::max()-delta) || (delta<0 && value_<std::numeric_limits<std::int64_t>::min()-delta)) return NA_INVALID_ARGUMENT;
            value_+=delta; point_=next_point; label_=next_label; ++effects_;
            reply.confirmed=1; reply.state=NA_SUCCEEDED;
            receipts_[next_receipt_]={p.action_id,NA_SUCCEEDED}; next_receipt_=(next_receipt_+1)%receipts_.size();
            return NA_OK;
        }
        return NA_UNSUPPORTED;
    }
    std::int64_t value() const noexcept { return value_; }
    std::uint64_t effects() const noexcept { return effects_; }
    void world_generation(std::uint64_t value) noexcept { world_=value; }
private:
    struct Receipt { std::uint64_t action_id=0; std::uint32_t state=0; };
    std::int64_t value_=41;
    std::uint64_t effects_=0,sequence_=0,world_=3;
    std::uint64_t host_=1,instance_=2;
    na_vector3 point_{100,200,300};
    std::array<char,NA_TEXT_BYTES> label_{};
    std::array<Receipt,64> receipts_{};
    std::size_t next_receipt_=0;
};
