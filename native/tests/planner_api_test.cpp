#include "planner.hpp"
#include <iostream>
int main(){
    static_assert(sizeof(na_planner_config)==568&&sizeof(na_planner_request)==880&&sizeof(na_planner_proposal)==344,"planner layouts");
    static_assert(offsetof(na_planner_request,options)==176&&offsetof(na_planner_proposal,transport)==160,"planner offsets");
    na_planner_config c{};c.struct_size=sizeof(c);na_handle h=99;na_planner_proposal p{};p.struct_size=sizeof(p);na_model_info info{};info.struct_size=sizeof(info);
#ifdef NA_TEST_PLANNER
    const auto config_status=NA_PERMISSION_DENIED,handle_status=NA_INVALID_HANDLE;
#else
    const auto config_status=NA_UNSUPPORTED,handle_status=NA_UNSUPPORTED;
#endif
    if(na_planner_open(&c,&h)!=config_status||h||na_planner_get(0,0,&p)!=handle_status||p.step_count||na_planner_review(0,0,0,0,&p)!=handle_status||na_planner_cancel(0,0)!=handle_status||na_planner_release(0,0)!=handle_status||na_planner_close(0)!=handle_status||na_planner_get_info(0,&info)!=handle_status)return 1;
    na_planner_request q{};if(na_planner_submit(0,0,0,&q,&h)!=handle_status||h)return 1;
    std::cout<<"{\"planner_api\":\"passed\",\"operations\":8}\n";return 0;
}
