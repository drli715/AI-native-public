#pragma once
#include "native_agent.hpp"
#include <native_agent/memory.h>
namespace native_agent_c {
class Memory final {
public:
    explicit Memory(const Runtime& runtime):runtime_(runtime.handle()) {}
    void open(na_handle host,const na_memory_config& c) const { check(na_memory_open(runtime_,host,&c)); }
    void close(na_handle host) const { check(na_memory_close(runtime_,host)); }
    void bind(na_handle agent,const na_memory_identity& id) const { check(na_memory_bind(runtime_,agent,&id)); }
    na_memory_receipt put(na_handle agent,const na_memory_update& update) const { na_memory_receipt out{}; out.struct_size=sizeof(out); check(na_memory_put(runtime_,agent,&update,&out)); return out; }
    na_memory_value get(na_handle agent,const na_memory_query& query) const { na_memory_value out{}; out.struct_size=sizeof(out); check(na_memory_get(runtime_,agent,&query,&out)); return out; }
    na_memory_stats_data stats(na_handle host) const { na_memory_stats_data out{}; out.struct_size=sizeof(out); check(na_memory_stats(runtime_,host,&out)); return out; }
    void flush(na_handle host) const { check(na_memory_flush(runtime_,host)); }
    void checkpoint(na_handle host) const { check(na_memory_checkpoint(runtime_,host)); }
private:
    na_handle runtime_;
};
}
