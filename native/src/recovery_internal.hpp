#pragma once
#include "native_agent/recovery.h"
#include "snapshot.hpp"
#include "lifecycle.hpp"
#include <memory>
namespace native_agent::detail {
class Cooperation;
class Recovery final {
public:
    Recovery(const na_recovery_config&);
    ~Recovery();
    na_status commit(Lifecycle&,Cooperation*,na_handle,na_handle,std::uint64_t);
    na_status restore(Lifecycle&,Cooperation*,na_handle,na_handle&);
    na_status charge(Lifecycle&,Cooperation*,na_handle,const na_recovery_charge&);
    na_status prepare(Lifecycle&,Cooperation*,na_handle,na_handle,std::uint32_t,std::uint64_t,na_dispatch&);
    na_status complete(Lifecycle&,Cooperation*,na_handle,na_handle,const na_command_reply*,na_action_info&);
    na_status checkpoint();
    void info(na_recovery_info&);
    na_status agent(std::uint32_t,na_recovery_agent&);
    na_status action(std::uint32_t,na_handle&);
    std::size_t storage_bytes() const noexcept;
private:
    struct Impl;std::unique_ptr<Impl> impl_;
};
}
