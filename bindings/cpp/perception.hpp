#pragma once
#include "native_agent.hpp"
#include <native_agent/perception.h>
#include <cstdint>
#include <vector>
namespace native_agent_c {
class Perception final {
public:
    explicit Perception(Runtime& runtime):runtime_(runtime) {}
    static na_perception_config defaults(bool images=true) { return {sizeof(na_perception_config),32,32,4,images?1u:0u,4194304,8388608,0,1000000000ULL,5000000}; }
    void open(na_handle host,const na_perception_config& c) { check(na_perception_open(runtime_.handle(),host,&c)); }
    void close(na_handle host) { check(na_perception_close(runtime_.handle(),host)); }
    na_handle publish(na_handle agent,const na_perception_frame& f,const std::uint8_t* data=nullptr,std::uint32_t size=0) { na_handle id=0; check(na_perception_publish(runtime_.handle(),agent,&f,data,size,&id)); return id; }
    na_perception_view acquire(na_handle agent,na_handle frame) { na_perception_view v{}; v.struct_size=sizeof(v); check(na_perception_acquire(runtime_.handle(),agent,frame,&v)); return v; }
    std::vector<std::uint8_t> read(na_handle lease,std::uint32_t offset,std::uint32_t size) { std::vector<std::uint8_t> bytes(size); std::uint32_t copied=0; check(na_perception_read(runtime_.handle(),lease,offset,bytes.data(),size,&copied)); return bytes; }
    na_status complete(na_handle lease,const na_perception_output* output,na_perception_completion& result) { result={}; result.struct_size=sizeof(result); return na_perception_complete(runtime_.handle(),lease,output,&result); }
    void release(na_handle frame) { check(na_perception_release(runtime_.handle(),frame)); }
    na_perception_stats stats(na_handle host) const { na_perception_stats s{}; s.struct_size=sizeof(s); check(na_perception_get_stats(runtime_.handle(),host,&s)); return s; }
private:
    Runtime& runtime_;
};
}
