#pragma once
#include <native_agent/c_api.h>
#include <stdexcept>
#include <string>
#include <utility>
namespace native_agent_c {
class StatusError : public std::runtime_error {
public:
    explicit StatusError(na_status status) : std::runtime_error("Native Agent status " + std::to_string(status)), status_(status) {}
    na_status status() const noexcept { return status_; }
private:
    na_status status_;
};
inline void check(na_status status) { if (status != NA_OK) throw StatusError(status); }
class Runtime final {
public:
    explicit Runtime(uint32_t capacity=64) {
        na_runtime_config config{sizeof(config), NA_ABI_MAJOR, NA_ABI_MINOR, capacity};
        check(na_runtime_create(&config, &handle_));
    }
    ~Runtime() { if (handle_) na_runtime_destroy(handle_); }
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    Runtime(Runtime&& other) noexcept : handle_(std::exchange(other.handle_, 0)) {}
    Runtime& operator=(Runtime&& other) noexcept {
        if (this != &other) { if (handle_) na_runtime_destroy(handle_); handle_ = std::exchange(other.handle_, 0); }
        return *this;
    }
    na_handle reserve() { na_handle result=0; check(na_agent_reserve(handle_, &result)); return result; }
    void release(na_handle agent) { check(na_agent_release(handle_, agent)); }
    bool active(na_handle agent) const { uint32_t value=0; check(na_agent_is_active(handle_, agent, &value)); return value != 0; }
    na_runtime_info info() const { na_runtime_info result{sizeof(result), 0, 0}; check(na_runtime_get_info(handle_, &result)); return result; }
    void close() { if (handle_) { check(na_runtime_destroy(handle_)); handle_=0; } }
    na_handle handle() const noexcept { return handle_; }
private:
    na_handle handle_ = 0;
};
}
