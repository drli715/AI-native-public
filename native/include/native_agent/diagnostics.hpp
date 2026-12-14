#pragma once
#include <cstdint>
#include <memory>
#if defined(_WIN32)
# if defined(NA_DIAGNOSTICS_BUILD)
#  define NA_DIAG_API __declspec(dllexport)
# else
#  define NA_DIAG_API __declspec(dllimport)
# endif
#else
# define NA_DIAG_API __attribute__((visibility("default")))
#endif
namespace native_agent {
// Optional bounded numeric event history. No credentials or arbitrary text.
class NA_DIAG_API Diagnostics final {
public:
    explicit Diagnostics(std::uint32_t capacity);
    ~Diagnostics();
    Diagnostics(const Diagnostics&) = delete;
    Diagnostics& operator=(const Diagnostics&) = delete;
    void push(std::uint64_t event);
    std::uint64_t latest() const;
    std::uint64_t overwritten() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
