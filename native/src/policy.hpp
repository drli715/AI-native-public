#pragma once
#include "native_agent/policy.h"
#include "lifecycle.hpp"
#include <array>
#include <thread>
#include <vector>
namespace native_agent::detail {
class Policies final {
public:
    explicit Policies(std::uint32_t capacity);
    bool busy() const;
    std::size_t storage_bytes() const;
    na_status load(na_handle,const na_policy_graph&,Lifecycle&);
    na_status tick(na_handle,const na_policy_tick_input&,na_policy_state&,Lifecycle&);
    na_status get(na_handle,na_policy_state&,Lifecycle&);
    na_status peek(na_handle,na_policy_state&);
    na_status resolve(na_handle,std::uint64_t,std::uint32_t,Lifecycle&);
    na_status interrupt(na_handle);
    na_status restart(na_handle,Lifecycle&);
    na_status clear(na_handle);
private:
    struct Slot {
        na_handle agent=0;
        std::thread::id owner;
        na_policy_graph graph{};
        na_policy_state state{};
        std::array<std::uint32_t,NA_POLICY_NODES> path{},cursor{};
        std::uint32_t depth=0,returned=0,resolved=0;
        bool returning=false;
    };
    std::vector<Slot> slots_;
    Slot* find(na_handle);
    static na_status validate(const na_policy_graph&);
    static void reset(Slot&);
    static void stop(Slot&,na_status);
    static na_status sync(Slot&,Lifecycle&);
};
}
