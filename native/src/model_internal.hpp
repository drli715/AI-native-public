#pragma once
#include "native_agent/model.h"
#include <atomic>
#include <array>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <functional>
namespace native_agent::models {
struct Reply { na_status status=NA_IO_ERROR; unsigned http=0; bool sent=false; std::string body; };
struct Signal { std::atomic<bool> cancel{false}; std::uint64_t deadline=0; };
// Transport is replaceable inside a native backend; test transports are never
// exposed through production ABI, command flags, endpoints, or config fields.
class Transport {
public:
    virtual ~Transport()=default;
    virtual Reply send(unsigned provider,const std::string& key,const std::string& body,Signal&)=0;
};
std::unique_ptr<Transport> https_transport();
std::string credential(const na_model_config&);
std::string payload(unsigned,unsigned,const na_model_request&,const std::vector<unsigned char>&);
na_status parse_reply(const std::string&,const na_model_request&,na_model_result&);
na_status validate(const na_model_config&);
na_status validate(const na_model_request&,const unsigned char*,unsigned);
const char* model_name(unsigned);
std::uint64_t now();
class Context final {
public:
    Context(na_model_config,std::string,std::unique_ptr<Transport>);
    ~Context();
    na_status submit(const na_model_request&,const unsigned char*,unsigned,na_handle&);
    // Trusted native module extension; never a public arbitrary-prompt API.
    using Parser=std::function<na_status(const std::string&,na_model_result&)>;
    na_status submit_custom(const na_model_request&,std::string,Parser,na_handle&);
    na_status get(na_handle,na_model_result&);
    na_status cancel(na_handle);
    na_status release(na_handle);
    na_status info(na_model_info&);
    na_status close();
private:
    struct Task {
        na_handle id=0; na_model_request request{}; na_model_result result{};
        std::string body; Parser parser; std::shared_ptr<Signal> signal; std::uint64_t admitted=0;
    };
    void work();
    na_model_config config_; std::string key_; std::unique_ptr<Transport> transport_;
    std::mutex mutex_; std::condition_variable cv_; std::array<Task,NA_MODEL_SLOTS> tasks_{};
    bool closing_=false; std::uint32_t admitted_=0,transmitted_=0,completed_=0;
    std::uint64_t reserved_=0,cost_=0; std::thread worker_;
};
}
