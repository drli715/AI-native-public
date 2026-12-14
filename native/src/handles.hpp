#pragma once
#include "native_agent/runtime.hpp"
namespace native_agent::detail {
enum class HandleKind:std::uint64_t { runtime=1,resource=2,host=3,session=4,agent=5,dispatch=6,action=9,perception_frame=10,perception_lease=11,policy_request=12,policy_revision=13,model=14,model_task=15,planner=16,weights=17,weight_lease=18 };
std::uint64_t new_handle(HandleKind kind);
void fence_handle(HandleKind kind,std::uint64_t saved);
}
