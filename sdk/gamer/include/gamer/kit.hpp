#pragma once
#include <native_agent/adapter.h>
#include <array>
#include <string>
namespace gamer {
// Entire strategy input: no seed, task id, host pointer, or raw transport packet.
struct PlayerView { std::array<unsigned,16> board{}; unsigned legal=0; std::uint64_t score=0,moves=0,maximum=0; };
struct Decision { unsigned action=0,evaluations=0; };
class Strategy { public: virtual ~Strategy()=default;virtual Decision choose(const PlayerView&) const=0; };
struct Task { std::string id,goal; unsigned seed=1,target=0,max_actions=0; };
class GameExtension {
public:
    virtual ~GameExtension()=default;
    virtual PlayerView observe(const na_observation&) const=0;
    virtual bool completed(const Task&,const PlayerView&) const=0;
    virtual bool transition(const PlayerView&,unsigned,const PlayerView&) const=0;
};
class HostDriver { public:virtual ~HostDriver()=default;virtual na_adapter_manifest discover()=0;virtual na_command_reply exchange(const na_command_packet&)=0; };
}
