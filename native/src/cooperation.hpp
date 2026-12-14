#pragma once
#include "native_agent/cooperation.h"
#include "lifecycle.hpp"
#include <memory>
namespace native_agent::detail {
// Owned by Entry; every operation runs under Entry metadata admission/lock.
class Cooperation final {
public:
    Cooperation();
    ~Cooperation();
    std::size_t storage_bytes() const noexcept;
    na_status open(Lifecycle&,na_handle,const na_coop_config&);
    na_status close(Lifecycle&,na_handle);
    na_status send(Lifecycle&,na_handle,const na_coop_message_request&,na_coop_message&);
    na_status receive(Lifecycle&,na_handle,const na_coop_receive_query&,na_coop_message&);
    na_status claim(Lifecycle&,na_handle,const na_coop_claim_request&,na_coop_claim_view&);
    na_status inspect(Lifecycle&,na_handle,const na_coop_claim_query&,na_coop_claim_view&);
    na_status update(Lifecycle&,na_handle,const na_coop_change&,na_coop_claim_view&);
    na_status resolve(Lifecycle&,na_handle,const na_coop_resolution&,na_coop_claim_view&);
    na_status stats(Lifecycle&,na_handle,na_coop_stats&);
    na_status save(Lifecycle&,na_handle,snapshot::Bytes&);
    na_status restore(Lifecycle&,na_handle,const snapshot::Bytes&,std::uint32_t&,std::uint32_t&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
