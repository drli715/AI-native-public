#include "native_agent/c_api.h"
#include "native_agent/model.h"
#include "native_agent/planner.h"
#include "native_agent/learning.h"
#include "native_agent/cooperation.h"
#include "native_agent/recovery.h"
#if defined(NA_TEST_COOPERATION) || defined(NA_TEST_RECOVERY)
#include "lifecycle_fixture.hpp"
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <iostream>
int main(int argc, char** argv) {
    if (argc!=2) return 2;
    const auto folder=std::filesystem::absolute("model-unload-"+std::to_string(GetCurrentProcessId()));
    if(std::filesystem::exists(folder))return 2;
    std::filesystem::create_directory(folder);
    const auto file=folder/".env";{std::ofstream env(file);env<<"AINATIVE_MODEL_KEY=unload-test-placeholder\n";}
    for (int i=0;i<100;++i) {
        auto library=LoadLibraryA(argv[1]); if (!library) return 1;
        auto create=reinterpret_cast<decltype(&na_runtime_create)>(GetProcAddress(library,"na_runtime_create"));
        auto destroy=reinterpret_cast<decltype(&na_runtime_destroy)>(GetProcAddress(library,"na_runtime_destroy"));
        if (!create || !destroy) return 1;
        na_runtime_config config{sizeof(config),1,0,1}; na_handle handle=0;
        if (create(&config,&handle)!=NA_OK) return 1;
#ifdef NA_TEST_COOPERATION
        auto attach=reinterpret_cast<decltype(&na_host_attach)>(GetProcAddress(library,"na_host_attach"));
        auto session_create=reinterpret_cast<decltype(&na_session_create)>(GetProcAddress(library,"na_session_create"));
        auto bind=reinterpret_cast<decltype(&na_agent_bind)>(GetProcAddress(library,"na_agent_bind"));
        auto coop_open=reinterpret_cast<decltype(&na_coop_open)>(GetProcAddress(library,"na_coop_open"));
        auto send=reinterpret_cast<decltype(&na_coop_send)>(GetProcAddress(library,"na_coop_send"));
        if(!attach||!session_create||!bind||!coop_open||!send)return 1;
        auto hc=lifecycle_config();na_handle host=0,session=0,agent=0;
        na_session_config sc{sizeof(sc),2,3,0,7};na_agent_binding ab{sizeof(ab),3,101,1};na_coop_config cc{sizeof(cc),2,2,2,1000000000};
        if(attach(handle,&hc,&host)||session_create(handle,host,&sc,&session)||bind(handle,session,&ab,&agent)||coop_open(handle,host,&cc))return 1;
        na_coop_message_request message{};message.struct_size=sizeof(message);message.channel=1;message.message_id=1;message.ttl_ns=1000000000;message.data_size=1;message.data[0]=42;na_coop_message result{};result.struct_size=sizeof(result);
        if(send(handle,agent,&message,&result))return 1;
#endif
#ifdef NA_TEST_RECOVERY
#ifndef NA_TEST_COOPERATION
        auto attach=reinterpret_cast<decltype(&na_host_attach)>(GetProcAddress(library,"na_host_attach"));
        auto hc=lifecycle_config();na_handle host=0;if(!attach||attach(handle,&hc,&host))return 1;
#endif
        auto recovery_open=reinterpret_cast<decltype(&na_recovery_open)>(GetProcAddress(library,"na_recovery_open"));
        auto recovery_commit=reinterpret_cast<decltype(&na_recovery_commit)>(GetProcAddress(library,"na_recovery_commit"));
        if(!recovery_open||!recovery_commit)return 1;
        const auto recovery_directory=folder/("recovery-"+std::to_string(i));const auto recovery_path=recovery_directory.u8string();
        na_recovery_config recovery_config{};recovery_config.struct_size=sizeof(recovery_config);recovery_config.journal_bytes_max=4194304;recovery_config.action_limit=4;
        if(recovery_path.size()>=sizeof(recovery_config.directory))return 1;
        std::memcpy(recovery_config.directory,recovery_path.c_str(),recovery_path.size()+1);
        na_recovery_info recovery_info{};recovery_info.struct_size=sizeof(recovery_info);
        if(recovery_open(handle,host,&recovery_config)||recovery_commit(handle,host,0,0,&recovery_info))return 1;
#endif
        if(destroy(handle)!=NA_OK)return 1;
#ifdef NA_TEST_RECOVERY
        auto unlocked=CreateFileW((recovery_directory/"recovery.nar").c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(unlocked==INVALID_HANDLE_VALUE)return 1;
        CloseHandle(unlocked);
        std::filesystem::remove(recovery_directory/"recovery.nar");std::filesystem::remove(recovery_directory/"recovery.present");std::filesystem::remove(recovery_directory);
#endif
#ifdef NA_TEST_LEARNING
        auto weights_open=reinterpret_cast<decltype(&na_weights_open)>(GetProcAddress(library,"na_weights_open"));
        auto weights_close=reinterpret_cast<decltype(&na_weights_close)>(GetProcAddress(library,"na_weights_close"));
        if(!weights_open||!weights_close)return 1;
        na_weights_config wc{};wc.struct_size=sizeof(wc);wc.max_versions=2;wc.max_leases=2;wc.max_mse=1;wc.evaluation.struct_size=sizeof(wc.evaluation);wc.evaluation.feature_count=1;wc.evaluation.sample_count=1;wc.evaluation.dataset_id=1;
        na_handle wh=0;if(weights_open(&wc,&wh)||weights_close(wh))return 1;
#endif
#ifdef NA_TEST_MODELS
        auto open=reinterpret_cast<decltype(&na_model_open)>(GetProcAddress(library,"na_model_open"));
        auto close=reinterpret_cast<decltype(&na_model_close)>(GetProcAddress(library,"na_model_close"));
        if(!open||!close)return 1;
        na_model_config model_config{};model_config.struct_size=sizeof(model_config);model_config.provider=1;model_config.queue_capacity=1;model_config.max_requests=1;model_config.timeout_ms=10;model_config.max_output_tokens=16;model_config.max_cost_micro_cny=100000;
        const auto path=file.u8string();if(path.size()>=sizeof(model_config.credential_file))return 1;std::copy(path.begin(),path.end(),model_config.credential_file);
        na_handle model=0;if(open(&model_config,&model)!=NA_OK||close(model)!=NA_OK)return 1;
#ifdef NA_TEST_PLANNER
        auto planner_open=reinterpret_cast<decltype(&na_planner_open)>(GetProcAddress(library,"na_planner_open"));
        auto planner_close=reinterpret_cast<decltype(&na_planner_close)>(GetProcAddress(library,"na_planner_close"));
        if(!planner_open||!planner_close)return 1;
        na_planner_config pc{};pc.struct_size=sizeof(pc);pc.allow_remote=1;pc.backend=model_config;
        na_handle planner=0;if(planner_open(&pc,&planner)!=NA_OK||planner_close(planner)!=NA_OK)return 1;
#endif
#endif
        if (!FreeLibrary(library)) return 1;
    }
    std::filesystem::remove(file);std::filesystem::remove(folder);
    std::cout << "100 dynamic load/create/cooperation/destroy/model/planner-worker-close/unload cycles passed\n";
    return 0;
}
