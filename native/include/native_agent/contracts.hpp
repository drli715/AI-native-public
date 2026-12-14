#pragma once
#include "contract.h"
#include "runtime.hpp"
namespace native_agent {
NA_API ErrorCode validate_version(const na_protocol_version& version) noexcept;
NA_API ErrorCode validate_capability(const na_capability& capability) noexcept;
NA_API ErrorCode validate_action(const na_action& action, const na_capability* capability, const na_validation_context& context) noexcept;
NA_API ErrorCode validate_observation(const na_observation& observation, const na_validation_context& context, std::uint64_t max_age_ns) noexcept;
NA_API const char* error_name(ErrorCode code) noexcept;
}
