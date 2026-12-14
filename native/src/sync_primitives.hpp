#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#include <windows.h>
#endif
namespace native_agent::detail {
#ifdef _WIN32
// Private synchronization only; these platform objects never cross the C ABI.
class MetadataMutex final {
public:
    explicit MetadataMutex(unsigned spins=0) noexcept:spins_(spins) {}
    MetadataMutex(const MetadataMutex&)=delete;
    MetadataMutex& operator=(const MetadataMutex&)=delete;
    void lock() noexcept {
        if(spins_) {
            if(TryAcquireSRWLockExclusive(&lock_)) return;
            for(unsigned i=0;i<spins_;++i) { YieldProcessor(); if(TryAcquireSRWLockExclusive(&lock_)) return; }
        }
        AcquireSRWLockExclusive(&lock_);
    }
    void unlock() noexcept { ReleaseSRWLockExclusive(&lock_); }
    SRWLOCK* native_handle() noexcept { return &lock_; }
private:
    SRWLOCK lock_=SRWLOCK_INIT;
    const unsigned spins_;
};
class MetadataCondition final {
public:
    MetadataCondition() noexcept=default;
    MetadataCondition(const MetadataCondition&)=delete;
    MetadataCondition& operator=(const MetadataCondition&)=delete;
    void notify_one() noexcept { WakeConditionVariable(&condition_); }
    void notify_all() noexcept { WakeAllConditionVariable(&condition_); }
    template<class Rep,class Period>
    std::cv_status wait_for(std::unique_lock<MetadataMutex>& guard,std::chrono::duration<Rep,Period> delay) {
        const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(delay).count();
        const auto ms=ns<=0?std::uint64_t{0}:(static_cast<std::uint64_t>(ns)+999999)/1000000;
        const auto maximum=static_cast<std::uint64_t>(std::numeric_limits<DWORD>::max()-1);
        const auto timeout=static_cast<DWORD>(ms<maximum?ms:maximum);
        // The OS atomically releases/reacquires this same exclusive SRW lock.
        // unique_lock continues to own it on return, including a timeout.
        if(SleepConditionVariableSRW(&condition_,guard.mutex()->native_handle(),timeout,0)) return std::cv_status::no_timeout;
        if(GetLastError()==ERROR_TIMEOUT) return std::cv_status::timeout;
        throw std::runtime_error("metadata condition wait failed");
    }
    template<class Rep,class Period,class Predicate>
    bool wait_for(std::unique_lock<MetadataMutex>& guard,std::chrono::duration<Rep,Period> delay,Predicate predicate) {
        const auto deadline=std::chrono::steady_clock::now()+delay;
        while(!predicate()) {
            const auto time=std::chrono::steady_clock::now();
            if(time>=deadline) return predicate();
            (void)wait_for(guard,deadline-time);
        }
        return true;
    }
private:
    CONDITION_VARIABLE condition_=CONDITION_VARIABLE_INIT;
};
#else
using MetadataMutex=std::mutex;
using MetadataCondition=std::condition_variable;
#endif
}
