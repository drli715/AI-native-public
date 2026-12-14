#include "handles.hpp"
#include <array>
#include <atomic>
namespace native_agent::detail {
namespace {std::array<std::atomic<std::uint64_t>,19> sequence{};}
void fence_handle(HandleKind kind,std::uint64_t saved) {
    const auto index=static_cast<std::size_t>(kind);constexpr std::uint64_t limit=(std::uint64_t{1}<<56)-1;
    if(!index||index>=sequence.size()||(saved>>56)!=index||(saved&limit)==limit)throw Error(ErrorCode::corrupt_data,"invalid saved identity");
    auto current=sequence[index].load(std::memory_order_relaxed);const auto target=saved&limit;
    while(current<target&&!sequence[index].compare_exchange_weak(current,target,std::memory_order_relaxed)){}
}
std::uint64_t new_handle(HandleKind kind) {
    constexpr std::uint64_t limit=(std::uint64_t{1}<<56)-1;
    const auto index=static_cast<std::size_t>(kind);
    if(!index||index>=sequence.size()) throw Error(ErrorCode::invalid_argument,"invalid handle kind");
    auto value=sequence[index].load(std::memory_order_relaxed);
    for(;;) {
        if(value==limit) throw Error(ErrorCode::capacity_exceeded,"handle identities exhausted");
        if(sequence[index].compare_exchange_weak(value,value+1,std::memory_order_relaxed)) return (static_cast<std::uint64_t>(kind)<<56)|(value+1);
    }
}
}
