#include "native_agent/contracts.hpp"
#include "adapter_internal.hpp"
#include <cmath>
#include <cstring>

namespace native_agent {
namespace {
bool name_ok(const char* text, std::size_t capacity) {
    auto end = static_cast<const char*>(std::memchr(text, 0, capacity));
    if (end == nullptr || end == text) return false;
    for (auto p = text; p != end; ++p)
        if (!( (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '.' || *p == '-')) return false;
    return true;
}
bool kind_ok(std::uint32_t kind) { return kind >= NA_BOOL && kind <= NA_ENTITY; }
bool permissions_ok(std::uint32_t permissions) { return permissions != 0 && (permissions & ~15u) == 0; }
ErrorCode context_ok(const na_validation_context& ctx, const na_identity& id) {
    if (ctx.struct_size < sizeof(ctx) || ctx.live_entity_count > NA_MAX_ENTITIES || !permissions_ok(ctx.granted_permissions) || ctx.agent_alive > 1)
        return ErrorCode::invalid_argument;
    if (!id.host_id || !id.instance_id || !id.world_generation || !id.session_id || !id.agent_id)
        return ErrorCode::invalid_argument;
    if (id.host_id != ctx.identity.host_id || id.instance_id != ctx.identity.instance_id || id.world_generation != ctx.identity.world_generation)
        return ErrorCode::stale_world;
    if (!ctx.agent_alive || id.agent_id != ctx.identity.agent_id || id.session_id != ctx.identity.session_id)
        return ErrorCode::invalid_handle;
    return ErrorCode::ok;
}
ErrorCode value_ok(const na_value& value, const na_validation_context& ctx) {
    if (!kind_ok(value.kind) || value.reserved) return ErrorCode::invalid_argument;
    switch (value.kind) {
    case NA_BOOL: if (value.integer != 0 && value.integer != 1) return ErrorCode::invalid_argument; break;
    case NA_REAL: if (!std::isfinite(value.real)) return ErrorCode::invalid_argument; break;
    case NA_VECTOR3: if (!std::isfinite(value.vector.x) || !std::isfinite(value.vector.y) || !std::isfinite(value.vector.z)) return ErrorCode::invalid_argument; break;
    case NA_TEXT: if (std::memchr(value.text, 0, sizeof(value.text)) == nullptr) return ErrorCode::invalid_argument; break;
    case NA_ENTITY:
        if (value.entity == 0) return ErrorCode::invalid_handle;
        for (std::uint32_t i = 0; i < ctx.live_entity_count; ++i) if (ctx.live_entities[i] == value.entity) return ErrorCode::ok;
        return ErrorCode::invalid_handle;
    default: break;
    }
    return ErrorCode::ok;
}
ErrorCode parameters_ok(const na_parameter* parameters, std::uint32_t count, const na_validation_context& ctx,bool known_names=false) {
    for (std::uint32_t i = 0; i < count; ++i) {
        if(!known_names) {
            if (!name_ok(parameters[i].name, NA_NAME_BYTES)) return ErrorCode::invalid_argument;
            for (std::uint32_t j = 0; j < i; ++j)
                if (std::strcmp(parameters[i].name, parameters[j].name) == 0) return ErrorCode::invalid_argument;
        }
        auto result = value_ok(parameters[i].value, ctx);
        if (result != ErrorCode::ok) return result;
    }
    return ErrorCode::ok;
}
}
ErrorCode validate_version(const na_protocol_version& v) noexcept {
    if (v.reserved || v.min_reader_minor > v.minor) return ErrorCode::invalid_argument;
    if (v.major != NA_PROTOCOL_MAJOR || v.min_reader_minor > NA_PROTOCOL_MINOR) return ErrorCode::unsupported_version;
    return ErrorCode::ok;
}
ErrorCode validate_capability(const na_capability& cap) noexcept {
    if (cap.struct_size < sizeof(cap) || cap.parameter_count > NA_MAX_PARAMETERS || !name_ok(cap.name, NA_NAME_BYTES) || !permissions_ok(cap.required_permissions) || cap.execution_thread > NA_HOST_MAIN_THREAD || cap.idempotency > NA_IDEMPOTENT || cap.supports_query > 1)
        return ErrorCode::invalid_argument;
    for (std::uint32_t i = 0; i < cap.parameter_count; ++i) {
        const auto& spec = cap.parameters[i];
        if (!name_ok(spec.name, NA_NAME_BYTES) || !kind_ok(spec.kind) || spec.required > 1 || spec.integer_min > spec.integer_max || !std::isfinite(spec.real_min) || !std::isfinite(spec.real_max) || spec.real_min > spec.real_max)
            return ErrorCode::invalid_argument;
        for (std::uint32_t j = 0; j < i; ++j) if (std::strcmp(spec.name, cap.parameters[j].name) == 0) return ErrorCode::invalid_argument;
    }
    return ErrorCode::ok;
}
static ErrorCode validate_action_impl(const na_action& action,const na_capability* cap,const na_validation_context& ctx,bool check_definition) noexcept {
    if (action.struct_size < sizeof(action) || action.parameter_count > NA_MAX_PARAMETERS || action.reserved || action.action_id == 0 || action.observation_sequence == 0 || action.priority < -100 || action.priority > 100 || !name_ok(action.capability, NA_NAME_BYTES))
        return ErrorCode::invalid_argument;
    auto result = validate_version(action.protocol);
    if (result != ErrorCode::ok) return result;
    result = context_ok(ctx, action.identity);
    if (result != ErrorCode::ok) return result;
    if (action.deadline_monotonic_ns <= ctx.now_monotonic_ns || action.valid_until_tick < ctx.host_tick) return ErrorCode::deadline_exceeded;
    if (action.observation_sequence != ctx.observation_sequence) return ErrorCode::stale_observation;
    if (cap == nullptr) return ErrorCode::unknown_capability;
    if(check_definition) { result=validate_capability(*cap); if(result!=ErrorCode::ok) return result; }
    if (std::strcmp(action.capability, cap->name) != 0) return ErrorCode::unknown_capability;
    if ((cap->required_permissions & ctx.granted_permissions) != cap->required_permissions) return ErrorCode::permission_denied;
    result = parameters_ok(action.parameters, action.parameter_count, ctx);
    if (result != ErrorCode::ok) return result;
    for (std::uint32_t i = 0; i < action.parameter_count; ++i) {
        const auto& param = action.parameters[i];
        const na_parameter_spec* spec = nullptr;
        for (std::uint32_t j = 0; j < cap->parameter_count; ++j) if (std::strcmp(param.name, cap->parameters[j].name) == 0) { spec = &cap->parameters[j]; break; }
        if (!spec || spec->kind != param.value.kind) return ErrorCode::invalid_argument;
        const auto& value = param.value;
        if (value.kind == NA_INT && (value.integer < spec->integer_min || value.integer > spec->integer_max)) return ErrorCode::invalid_argument;
        if (value.kind == NA_REAL && (value.real < spec->real_min || value.real > spec->real_max)) return ErrorCode::invalid_argument;
        if (value.kind == NA_VECTOR3 && (value.vector.x < spec->real_min || value.vector.x > spec->real_max || value.vector.y < spec->real_min || value.vector.y > spec->real_max || value.vector.z < spec->real_min || value.vector.z > spec->real_max)) return ErrorCode::invalid_argument;
    }
    for (std::uint32_t i = 0; i < cap->parameter_count; ++i) {
        bool present = false;
        for (std::uint32_t j = 0; j < action.parameter_count; ++j) if (std::strcmp(cap->parameters[i].name, action.parameters[j].name) == 0) present = true;
        if (cap->parameters[i].required && !present) return ErrorCode::invalid_argument;
    }
    return ErrorCode::ok;
}
ErrorCode validate_action(const na_action& a,const na_capability* cap,const na_validation_context& c) noexcept { return validate_action_impl(a,cap,c,true); }
static ErrorCode validate_observation_impl(const na_observation& obs,const na_validation_context& ctx,std::uint64_t max_age_ns,bool known_names) noexcept {
    if (obs.struct_size < sizeof(obs) || obs.state_count > NA_MAX_PARAMETERS || obs.reserved || !obs.sequence || !permissions_ok(obs.permissions)) return ErrorCode::invalid_argument;
    auto result = validate_version(obs.protocol);
    if (result != ErrorCode::ok) return result;
    result = context_ok(ctx, obs.identity);
    if (result != ErrorCode::ok) return result;
    if ((obs.permissions & ctx.granted_permissions) != obs.permissions) return ErrorCode::permission_denied;
    if (obs.sampled_monotonic_ns > ctx.now_monotonic_ns) return ErrorCode::invalid_argument;
    if (ctx.now_monotonic_ns - obs.sampled_monotonic_ns > max_age_ns || obs.sequence < ctx.observation_sequence || obs.host_tick > ctx.host_tick || obs.simulation_ns > ctx.simulation_ns)
        return ErrorCode::stale_observation;
    return parameters_ok(obs.state,obs.state_count,ctx,known_names);
}
ErrorCode validate_observation(const na_observation& obs,const na_validation_context& ctx,std::uint64_t age) noexcept { return validate_observation_impl(obs,ctx,age,false); }
namespace detail {
na_status validate_known_action(const na_action& a,const na_capability& cap,const na_validation_context& c) noexcept { return static_cast<na_status>(validate_action_impl(a,&cap,c,false)); }
na_status validate_mapped_observation(const na_observation& o,const na_validation_context& c,std::uint64_t age) noexcept { return static_cast<na_status>(validate_observation_impl(o,c,age,true)); }
}
const char* error_name(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::ok: return "ok";
    case ErrorCode::invalid_argument: return "invalid_argument";
    case ErrorCode::unsupported_version: return "unsupported_version";
    case ErrorCode::invalid_handle: return "invalid_handle";
    case ErrorCode::capacity_exceeded: return "capacity_exceeded";
    case ErrorCode::unknown_capability: return "unknown_capability";
    case ErrorCode::stale_world: return "stale_world";
    case ErrorCode::permission_denied: return "permission_denied";
    case ErrorCode::deadline_exceeded: return "deadline_exceeded";
    case ErrorCode::unsupported: return "unsupported";
    case ErrorCode::buffer_too_small: return "buffer_too_small";
    case ErrorCode::internal_error: return "internal_error";
    case ErrorCode::stale_observation: return "stale_observation";
    case ErrorCode::wrong_thread: return "wrong_thread";
    case ErrorCode::paused: return "paused";
    case ErrorCode::disconnected: return "disconnected";
    case ErrorCode::conflict: return "conflict";
    case ErrorCode::busy: return "busy";
    case ErrorCode::io_error: return "io_error";
    case ErrorCode::corrupt_data: return "corrupt_data";
    case ErrorCode::not_found: return "not_found";
    case ErrorCode::backpressure: return "backpressure";
    case ErrorCode::persistence_late: return "persistence_late";
    case ErrorCode::cancelled: return "cancelled";
    }
    return "unknown_error";
}
}
