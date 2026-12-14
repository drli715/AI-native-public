#pragma once
#include "native_agent/perception.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>
namespace native_agent::detail {
class Lifecycle;
class Perception final {
public:
    struct Budget { std::atomic<std::uint64_t> bytes{0},readers{0},payloads{0}; };
    struct Data {
        na_perception_frame frame{};
        std::vector<std::uint8_t> pixels;
        std::shared_ptr<Budget> budget;
        ~Data() { if(budget) { budget->bytes.fetch_sub(pixels.size()); budget->payloads.fetch_sub(1); } }
    };
    explicit Perception(const na_perception_config& c,std::uint32_t agents);
    bool busy() const;
    na_status prepare(const na_perception_frame&,const na_agent_info&,std::uint64_t host_max_age,na_perception_frame&);
    na_status publish(const na_perception_frame&,const std::uint8_t*,std::uint32_t,na_handle&,Lifecycle&);
    void prune(Lifecycle&);
    na_status acquire(na_handle,na_handle,const na_agent_info&,na_perception_view&);
    na_status read(na_handle,std::shared_ptr<Data>&);
    na_status complete(na_handle,const na_agent_info*,const na_perception_output*,na_perception_completion&);
    na_status release(na_handle);
    void stats(na_perception_stats&) const;
    na_status current(const Data&,const na_agent_info&) const;
    bool leased(na_handle,na_handle&) const;
    void record_copy(std::uint32_t,std::uint64_t);
    void reject() { ++metrics_.rejected; }
private:
    struct Slot { na_handle id=0; std::shared_ptr<Data> data; };
    struct Lease { na_handle id=0,frame=0; std::uint64_t started=0; std::shared_ptr<Data> data; };
    struct Stream { na_handle agent=0; std::uint64_t sequence=0,event_sequence=0; na_observation baseline{}; };
    na_perception_config config_;
    std::shared_ptr<Budget> budget_=std::make_shared<Budget>();
    std::array<Slot,NA_PERCEPTION_FRAMES> frames_{};
    std::array<Lease,NA_PERCEPTION_LEASES> leases_{};
    std::vector<Stream> streams_;
    na_perception_stats metrics_{};
};
}
