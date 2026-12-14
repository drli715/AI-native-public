#pragma once
#include "native_agent/adapter.h"
#include <cstdint>
namespace native_agent::detail {
// Definitions/names below are known only after manifest validation. Values,
// identity, time, permissions, entity liveness and caller parameter names remain checked.
na_status validate_known_action(const na_action&,const na_capability&,const na_validation_context&) noexcept;
na_status validate_mapped_observation(const na_observation&,const na_validation_context&,std::uint64_t) noexcept;
// Only Lifecycle may use these: attach copied and validated the manifest, and
// session_create validated its direction. Dynamic requests/replies/context are
// still fully checked; external stateless adapter APIs never use this path.
na_status adapter_prepare_registered(const na_adapter_manifest*,const na_adapter_request*,const na_validation_context*,na_command_packet*) noexcept;
na_status adapter_complete_registered(const na_adapter_manifest*,const na_command_packet*,const na_command_reply*,const na_validation_context*,na_adapter_response*) noexcept;
}
