#pragma once
// Private N07 storage module. Principals must be resolved by the trusted lifecycle
// layer; this is not a public authorization or game-state restoration interface.
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace native_agent::storage {
enum class Code : std::uint32_t {
    ok, invalid, conflict, capacity, backpressure, io_error, corrupt,
    incompatible, busy, not_found, window_exceeded
};
enum class Scope : std::uint32_t { actor=1, session=2, team=3 };
enum class Tier : std::uint32_t { memory=0, ordinary=1, critical=2 };
// Stable application identities, never Runtime/session/Agent handles.
struct Principal {
    std::uint64_t host=0, instance=0, world=0, team=0, session=0, actor=0;
    std::uint32_t direction=0,permissions=0;
};
struct Config {
    std::filesystem::path directory;
    std::uint32_t max_entries=4096, event_capacity=4096, critical_capacity=256;
    std::uint32_t batch_max=256, flush_ms=25, window_ms=100;
    std::uint64_t journal_bytes_max=67108864, checkpoint_bytes_max=8388608;
    // Internal test seam only: return false to inject an OS-operation failure.
    // Not serialized, exported through C ABI, or installed with the SDK.
    std::function<bool(const char*)> fault;
};
struct Value {
    std::vector<std::uint8_t> bytes;
    std::uint64_t version=0, sequence=0;
    Tier tier=Tier::memory;
    bool durable=false;
};
struct WriteResult {
    Code code=Code::ok;
    std::uint64_t version=0, sequence=0, lock_wait_ns=0;
};
struct Stats {
    std::uint64_t accepted=0, durable_sequence=0, last_sequence=0;
    std::uint64_t ordinary_pending=0, critical_pending=0, ordinary_peak=0, critical_peak=0;
    std::uint64_t rejected=0, journal_bytes=0, checkpoint_bytes=0, entries=0;
    std::uint64_t oldest_pending_ns=0, max_persist_ns=0, flushes=0;
    Code health=Code::ok;
};
class StoreError final : public std::exception {
public:
    explicit StoreError(Code code):code_(code) {}
    const char* what() const noexcept override { return "native storage open failed"; }
    Code code() const noexcept { return code_; }
private:
    Code code_;
};
class MemoryStore final {
public:
    explicit MemoryStore(Config);
    ~MemoryStore();
    MemoryStore(const MemoryStore&)=delete;
    MemoryStore& operator=(const MemoryStore&)=delete;
    // expected_version=0 creates only; every update requires an exact version.
    // Tier is immutable for a key. Ordinary/critical values remain visibly
    // unconfirmed until their sequence reaches the durable watermark.
    WriteResult put(const Principal&,Scope,const std::string&,const std::vector<std::uint8_t>&,std::uint64_t expected_version,Tier);
    Code get(const Principal&,Scope,const std::string&,Value&);
    Code barrier();
    Code checkpoint();
    Stats stats();
    // Native evidence harness: samples are drained, never retained unboundedly.
    std::vector<std::uint64_t> drain_persistence_samples();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
