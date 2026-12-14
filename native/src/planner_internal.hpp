#pragma once
#include "native_agent/planner.h"
#include <string>
#ifdef NA_PLANNER_TEST
#include "model_internal.hpp"
#endif
namespace native_agent::planning {
na_status validate(const na_planner_request&);
std::string payload(unsigned provider,unsigned output,const na_planner_request&);
na_status parse(const std::string&,const na_planner_request&,na_planner_proposal&,na_model_result&);
#ifdef NA_PLANNER_TEST
na_handle open_test(const na_planner_config&,std::unique_ptr<models::Transport>);
#endif
}
