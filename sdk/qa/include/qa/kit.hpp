#pragma once
// QA extension contracts. Game rules belong to host/judge adapters, never the core.
#include <native_agent/adapter.h>
#include <string>
#include <vector>
namespace qa {
struct Case { std::string id; unsigned seed=1,steps=12; std::string scenario="none"; unsigned at=3; };
struct Finding { std::string field,expected,actual; explicit operator bool() const { return !field.empty(); } };
class CaseGenerator {
public:
    virtual ~CaseGenerator()=default;
    virtual std::vector<Case> generate(unsigned first,unsigned count,unsigned steps,const std::string& scenario)=0;
};
// No scenario, expected label, seed, or host truth is passed to a judge.
class Judge {
public:
    virtual ~Judge()=default;
    virtual unsigned choose(const na_observation& before) const=0;
    virtual Finding compare(const na_observation& before,unsigned action,const na_observation& after) const=0;
};
class HostDriver {
public:
    virtual ~HostDriver()=default;
    virtual na_adapter_manifest discover()=0;
    virtual na_command_reply exchange(const na_command_packet&)=0;
};
}
