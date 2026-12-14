#include "debug.hpp"
#include "policy.hpp"
#include "lifecycle_fixture.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <vector>
#include <memory>
using namespace native_agent_c;
static std::uint64_t now(){std::uint64_t n=0;check(na_monotonic_ns(&n));return n;}
int main(int argc,char** argv){try {
    if(argc!=2)return 2;
    Runtime rt(16);Lifecycle life(rt);Policy policy(rt);auto c=lifecycle_config();c.entity_count=16;c.manifest.max_observation_age_ns=600000000000ULL;
    for(unsigned i=0;i<16;++i)c.entities[i]={101+i,1+i};
    auto host=life.attach(c);auto session=life.session(host,{sizeof(na_session_config),2,1,0,1});
    std::vector<na_handle> agents;std::vector<na_observation> observations;
    na_policy_graph g{};g.struct_size=sizeof(g);g.version=1;g.node_count=1;g.nodes[0].kind=NA_POLICY_CONDITION;g.nodes[0].expected_kind=NA_INT;g.nodes[0].expected=42;std::strcpy(g.nodes[0].key,"score");
    for(unsigned i=0;i<16;++i){auto a=life.bind(session,{sizeof(na_agent_binding),1,101+i,1+i});agents.push_back(a);auto o=lifecycle_observation(rt.handle(),a,1);o.state_count=1;std::strcpy(o.state[0].name,"score");o.state[0].value.kind=NA_INT;o.state[0].value.integer=42;life.observe(a,o);observations.push_back(o);policy.load(a,g);}
    std::ofstream raw(argv[1],std::ios::out|std::ios::binary);if(!raw)return 3;raw<<"round,enabled,frame,ns\n";std::cout<<"{\"runs\":[";
    for(unsigned run=0;run<6;++run){const bool enabled=run%2;std::unique_ptr<Debug> debug;if(enabled)debug=std::make_unique<Debug>(rt.handle(),4096);
        std::vector<std::uint64_t> samples;samples.reserve(10000);std::uint64_t checksum=0;
        for(unsigned frame=0;frame<11000;++frame){auto start=now();for(unsigned j=0;j<16;++j){auto p=policy.tick(agents[j],observations[j]);if(frame>=1000)checksum+=p.state;}auto elapsed=now()-start;if(frame>=1000){samples.push_back(elapsed);raw<<run/2<<','<<enabled<<','<<frame-1000<<','<<elapsed<<'\n';}}
        std::sort(samples.begin(),samples.end());auto stats=debug?debug->stats():na_trace_stats{};
        if(run)std::cout<<',';
        std::cout<<"{\"round\":"<<run/2<<",\"enabled\":"<<(enabled?"true":"false")<<",\"p50_ns\":"<<samples[4999]<<",\"p95_ns\":"<<samples[9499]<<",\"p99_ns\":"<<samples[9899]<<",\"checksum\":"<<checksum<<",\"reserved_bytes\":"<<stats.reserved_bytes<<",\"recorded\":"<<stats.recorded<<",\"overwritten\":"<<stats.overwritten<<'}';
    }
    std::cout<<"]}\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
