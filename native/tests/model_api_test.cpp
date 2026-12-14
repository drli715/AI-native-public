#include "model.hpp"
#include <cstring>
#include <iostream>
#include <stdexcept>
using namespace native_agent_c;
int main() {
    try {
        static_assert(sizeof(na_model_config)==552&&sizeof(na_model_request)==1184&&sizeof(na_model_result)==184&&sizeof(na_model_info)==120,"model ABI");
        unsigned checks=0;auto require=[&](bool b){++checks;if(!b)throw std::runtime_error("model C/C++ ABI");};
        na_handle h=99,t=99;na_model_config c=Models::defaults(0);
#ifdef NA_TEST_MODELS
        require(na_model_open(&c,&h)==NA_INVALID_ARGUMENT&&h==0);require(na_model_open(nullptr,&h)==NA_INVALID_ARGUMENT);require(na_model_open(&c,nullptr)==NA_INVALID_ARGUMENT);
        na_model_request q{};q.struct_size=sizeof(q);require(na_model_submit(0,&q,nullptr,0,&t)==NA_INVALID_HANDLE&&t==0);require(na_model_submit(0,nullptr,nullptr,0,&t)==NA_INVALID_ARGUMENT);
        na_model_result r{};r.struct_size=sizeof(r);require(na_model_get(0,0,&r)==NA_INVALID_HANDLE&&r.state==0);require(na_model_get(0,0,nullptr)==NA_INVALID_ARGUMENT);
        require(na_model_cancel(0,0)==NA_INVALID_HANDLE&&na_model_release(0,0)==NA_INVALID_HANDLE);na_model_info info{};info.struct_size=sizeof(info);require(na_model_get_info(0,&info)==NA_INVALID_HANDLE&&info.live_tasks==0);require(na_model_close(0)==NA_INVALID_HANDLE);
        for(unsigned i=0;i<100;++i){c.provider=i%2+1;c.max_cost_micro_cny=0;require(na_model_open(&c,&h)==NA_INVALID_ARGUMENT&&h==0);}
#else
        require(na_model_open(&c,&h)==NA_UNSUPPORTED&&h==0);require(na_model_submit(0,nullptr,nullptr,0,&t)==NA_UNSUPPORTED&&t==0);na_model_result r{};r.struct_size=sizeof(r);require(na_model_get(0,0,&r)==NA_UNSUPPORTED);require(na_model_cancel(0,0)==NA_UNSUPPORTED);require(na_model_release(0,0)==NA_UNSUPPORTED);na_model_info info{};info.struct_size=sizeof(info);require(na_model_get_info(0,&info)==NA_UNSUPPORTED);require(na_model_close(0)==NA_UNSUPPORTED);
#endif
        std::cout<<"{\"model_api_checks\":"<<checks<<",\"status\":\"passed\"}\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
