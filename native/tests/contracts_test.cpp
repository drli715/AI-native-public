#include "native_agent/contracts.hpp"
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <type_traits>
using namespace native_agent;
int checks = 0;
void expect(ErrorCode actual, ErrorCode expected) {
    ++checks;
    if (actual != expected) { std::cerr << "check " << checks << ": " << error_name(actual) << " expected " << error_name(expected) << '\n'; throw std::runtime_error("contract rejection mismatch"); }
}
int main() {
    static_assert(std::is_standard_layout<na_action>::value && std::is_trivially_copyable<na_action>::value, "POD contract required");
    try {
        na_validation_context ctx{};
        ctx.struct_size = sizeof(ctx); ctx.identity = {1, 2, 3, 4, 5}; ctx.granted_permissions = NA_PLAYER;
        ctx.agent_alive = 1; ctx.host_tick = 10; ctx.simulation_ns = 1000; ctx.now_monotonic_ns = 10000;
        ctx.observation_sequence = 9; ctx.live_entity_count = 1; ctx.live_entities[0] = 77;
        na_capability cap{};
        cap.struct_size = sizeof(cap); std::strcpy(cap.name, "act"); cap.required_permissions = NA_PLAYER;
        cap.parameter_count = 1; std::strcpy(cap.parameters[0].name, "target"); cap.parameters[0].required = 1;
        cap.parameters[0].integer_min = -10; cap.parameters[0].integer_max = 10;
        cap.parameters[0].real_min = -10; cap.parameters[0].real_max = 10;
        na_action action{};
        action.struct_size = sizeof(action); action.protocol = {1, 0, 0, 0}; action.identity = ctx.identity;
        action.action_id = 6; action.observation_sequence = 9; action.deadline_monotonic_ns = 10001;
        action.valid_until_tick = 10; std::strcpy(action.capability, "act"); action.parameter_count = 1;
        std::strcpy(action.parameters[0].name, "target");
        for (std::uint32_t kind = NA_BOOL; kind <= NA_ENTITY; ++kind) {
            cap.parameters[0].kind = kind; action.parameters[0].value.kind = kind;
            action.parameters[0].value.integer = 1; action.parameters[0].value.real = 1;
            action.parameters[0].value.vector = {1, 2, 3}; action.parameters[0].value.entity = 77;
            std::strcpy(action.parameters[0].value.text, "text");
            expect(validate_action(action, &cap, ctx), ErrorCode::ok);
        }
        auto check_action = [&](auto mutate, ErrorCode expected) { auto copy = action; mutate(copy); expect(validate_action(copy, &cap, ctx), expected); };
        check_action([](auto& a) { a.struct_size = 1; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.parameter_count = 9; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.protocol.major = 2; }, ErrorCode::unsupported_version);
        check_action([](auto& a) { a.protocol.minor = 1; }, ErrorCode::ok);
        check_action([](auto& a) { a.protocol.minor = 1; a.protocol.min_reader_minor = 1; }, ErrorCode::unsupported_version);
        check_action([](auto& a) { a.protocol.min_reader_minor = 1; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.identity.instance_id++; }, ErrorCode::stale_world);
        check_action([](auto& a) { a.identity.host_id++; }, ErrorCode::stale_world);
        check_action([](auto& a) { a.identity.world_generation++; }, ErrorCode::stale_world);
        check_action([](auto& a) { a.identity.agent_id++; }, ErrorCode::invalid_handle);
        check_action([](auto& a) { a.identity.session_id++; }, ErrorCode::invalid_handle);
        check_action([](auto& a) { a.identity.agent_id = 0; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.action_id = 0; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.deadline_monotonic_ns = 10000; }, ErrorCode::deadline_exceeded);
        check_action([](auto& a) { a.valid_until_tick = 9; }, ErrorCode::deadline_exceeded);
        check_action([](auto& a) { a.observation_sequence = 8; }, ErrorCode::stale_observation);
        check_action([](auto& a) { a.observation_sequence = 10; }, ErrorCode::stale_observation);
        check_action([](auto& a) { a.priority = 101; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { std::strcpy(a.capability, "missing"); }, ErrorCode::unknown_capability);
        check_action([](auto& a) { std::memset(a.capability, 'x', NA_NAME_BYTES); }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.parameter_count = 0; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.parameter_count = 2; a.parameters[1] = a.parameters[0]; }, ErrorCode::invalid_argument);
        check_action([](auto& a) { a.parameters[0].value.entity = 78; }, ErrorCode::invalid_handle);
        check_action([](auto& a) { a.parameters[0].value.kind = NA_TEXT; }, ErrorCode::invalid_argument);
        expect(validate_action(action, nullptr, ctx), ErrorCode::unknown_capability);
        auto bad_ctx = ctx; bad_ctx.agent_alive = 0;
        expect(validate_action(action, &cap, bad_ctx), ErrorCode::invalid_handle);
        bad_ctx = ctx; bad_ctx.live_entity_count = 65;
        expect(validate_action(action, &cap, bad_ctx), ErrorCode::invalid_argument);
        auto bad_cap = cap; bad_cap.required_permissions = NA_QA;
        expect(validate_action(action, &bad_cap, ctx), ErrorCode::permission_denied);
        bad_cap = cap; bad_cap.parameters[0].integer_min = 20;
        expect(validate_capability(bad_cap), ErrorCode::invalid_argument);
        for (auto kind : {NA_BOOL, NA_INT, NA_REAL, NA_TEXT, NA_VECTOR3}) {
            cap.parameters[0].kind = kind; action.parameters[0].value.kind = kind;
            auto bad = action;
            if (kind == NA_BOOL) bad.parameters[0].value.integer = 2;
            if (kind == NA_INT) bad.parameters[0].value.integer = 11;
            if (kind == NA_REAL) bad.parameters[0].value.real = std::numeric_limits<double>::quiet_NaN();
            if (kind == NA_TEXT) std::memset(bad.parameters[0].value.text, 'x', NA_TEXT_BYTES);
            if (kind == NA_VECTOR3) bad.parameters[0].value.vector.x = std::numeric_limits<double>::infinity();
            expect(validate_action(bad, &cap, ctx), ErrorCode::invalid_argument);
        }
        na_observation obs{};
        obs.struct_size = sizeof(obs); obs.protocol = {1, 0, 0, 0}; obs.identity = ctx.identity;
        obs.sequence = 9; obs.host_tick = 10; obs.simulation_ns = 1000; obs.sampled_monotonic_ns = 9999;
        obs.permissions = NA_PLAYER; obs.wall_utc_ms = 1;
        expect(validate_observation(obs, ctx, 10), ErrorCode::ok);
        auto check_obs = [&](auto mutate, ErrorCode expected) { auto copy = obs; mutate(copy); expect(validate_observation(copy, ctx, 10), expected); };
        check_obs([](auto& o) { o.sampled_monotonic_ns = 9989; }, ErrorCode::stale_observation);
        check_obs([](auto& o) { o.sampled_monotonic_ns = 10001; }, ErrorCode::invalid_argument);
        check_obs([](auto& o) { o.sequence = 8; }, ErrorCode::stale_observation);
        check_obs([](auto& o) { o.host_tick++; }, ErrorCode::stale_observation);
        check_obs([](auto& o) { o.simulation_ns++; }, ErrorCode::stale_observation);
        check_obs([](auto& o) { o.wall_utc_ms = UINT64_MAX; }, ErrorCode::ok);
        check_obs([](auto& o) { o.permissions = NA_QA; }, ErrorCode::permission_denied);
        check_obs([](auto& o) { o.identity.world_generation++; }, ErrorCode::stale_world);
        std::cout << checks << " contract cases passed (types, versions, permissions, identity, lifetime and time)\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
