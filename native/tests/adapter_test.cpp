#include "fixture.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
int checks=0;
void expect(bool condition) { ++checks; if(!condition) throw std::runtime_error("adapter check "+std::to_string(checks)+" failed"); }
na_adapter_manifest fixture_manifest() {
    na_adapter_manifest m{}; m.struct_size=sizeof(m); m.schema_major=1; m.directions=15;
    m.features=NA_HOST_OBSERVE|NA_HOST_RESULTS|NA_HOST_QUERY; m.granted_permissions=15; m.transport_kind=1;
    m.host_id=1; m.instance_id=2; m.world_generation=3; m.max_observation_age_ns=1000000000; m.coordinate_scale=0.01;
    std::strcpy(m.adapter_id,"fixture_adapter"); std::strcpy(m.game_build,"stateful-native-fixture-1"); std::strcpy(m.host_protocol,"NAP1"); std::strcpy(m.observe_command,"inspect"); std::strcpy(m.coordinate_frame,"host_xyz_aligned");
    m.mapping_count=1; auto& map=m.mappings[0]; map.directions=15;
    map.capability.struct_size=sizeof(map.capability); map.capability.required_permissions=NA_PLAYER; map.capability.supports_query=1;
    std::strcpy(map.capability.name,"counter.change"); std::strcpy(map.execute_command,"apply"); std::strcpy(map.query_command,"lookup");
    map.capability.parameter_count=3;
    const char* source[]={"delta","note","position"}; const char* target[]={"amount","label","point"}; const std::uint32_t kinds[]={NA_INT,NA_TEXT,NA_VECTOR3};
    for(int i=0;i<3;++i) { auto& spec=map.capability.parameters[i]; std::strcpy(spec.name,source[i]); std::strcpy(map.argument_names[i],target[i]); spec.kind=kinds[i]; spec.required=i==0; spec.integer_min=-10; spec.integer_max=10; spec.real_min=-10; spec.real_max=10; }
    m.observation_count=4;
    const char* fields[]={"counter","point","label","private"}; const char* names[]={"score","position","note","truth"}; const std::uint32_t types[]={NA_INT,NA_VECTOR3,NA_TEXT,NA_INT};
    for(int i=0;i<4;++i) { auto& o=m.observations[i]; std::strcpy(o.source,fields[i]); std::strcpy(o.target,names[i]); o.kind=types[i]; o.permissions=i==3?NA_QA:NA_PLAYER; o.required=1; }
    m.requirement_count=1; std::strcpy(m.requirements[0].capability,"counter.change"); m.requirements[0].directions=15;
    return m;
}
int main() {
    try {
        auto m=fixture_manifest(); na_adapter_report report{}; report.struct_size=sizeof(report);
        expect(na_adapter_preflight(&m,15,&report)==NA_OK && report.ready);
        auto invalid=m; invalid.schema_major=2; expect(na_adapter_preflight(&invalid,1,&report)==NA_UNSUPPORTED_VERSION);
        invalid=m; invalid.mapping_count=9; expect(na_adapter_preflight(&invalid,1,&report)==NA_INVALID_ARGUMENT);
        invalid=m; invalid.coordinate_scale=std::numeric_limits<double>::infinity(); expect(na_adapter_preflight(&invalid,1,&report)==NA_INVALID_ARGUMENT);
        invalid=m; invalid.coordinate_scale=0; expect(na_adapter_preflight(&invalid,1,&report)==NA_INVALID_ARGUMENT);
        invalid=m; std::memset(invalid.adapter_id,'x',NA_NAME_BYTES); expect(na_adapter_preflight(&invalid,1,&report)==NA_INVALID_ARGUMENT);
        invalid=m; invalid.observations[1]=invalid.observations[0]; expect(na_adapter_preflight(&invalid,1,&report)==NA_INVALID_ARGUMENT);
        invalid=m; invalid.host_id=0; expect(na_adapter_preflight(&invalid,1,&report)==NA_UNSUPPORTED && report.gaps[0].code==NA_GAP_IDENTITY);
        invalid=m; invalid.observation_count=0; expect(na_adapter_preflight(&invalid,1,&report)==NA_UNSUPPORTED && report.gaps[0].code==NA_GAP_OBSERVATION);
        invalid=m; invalid.features=NA_HOST_OBSERVE; invalid.mappings[0].capability.supports_query=0; invalid.mappings[0].query_command[0]=0;
        expect(na_adapter_preflight(&invalid,1,&report)==NA_UNSUPPORTED && report.gaps[0].code==NA_GAP_FEEDBACK);
        invalid=m; std::strcpy(invalid.requirements[0].capability,"missing.capability"); expect(na_adapter_preflight(&invalid,15,&report)==NA_UNSUPPORTED && report.gap_count==4);
        invalid=m; invalid.requirement_count=0; expect(na_adapter_preflight(&invalid,15,&report)==NA_UNSUPPORTED && report.gap_count==4);
        invalid=m; invalid.requirement_count=16;
        for(int i=0;i<16;++i) { auto n="missing."+std::to_string(i); std::strcpy(invalid.requirements[i].capability,n.c_str()); invalid.requirements[i].directions=15; }
        expect(na_adapter_preflight(&invalid,15,&report)==NA_UNSUPPORTED && report.gap_count==32 && report.omitted_count==32);
        invalid=m; auto extra=m.mappings[0]; std::strcpy(extra.capability.name,"other.change"); expect(na_adapter_add_mapping(&invalid,&extra)==NA_OK && invalid.mapping_count==2);
        expect(na_adapter_add_mapping(&invalid,&extra)==NA_INVALID_ARGUMENT && invalid.mapping_count==2);
        na_validation_context ctx{}; ctx.struct_size=sizeof(ctx); ctx.identity={1,2,3,4,5}; ctx.agent_alive=1; ctx.granted_permissions=NA_PLAYER; na_monotonic_ns(&ctx.now_monotonic_ns);
        na_adapter_request request{}; request.struct_size=sizeof(request); request.operation=NA_ADAPTER_OBSERVE; request.direction=NA_GAMER_DIRECTION; request.request_id=1; request.deadline_monotonic_ns=ctx.now_monotonic_ns+30000000000ULL;
        native_agent_c::CommandAdapter adapter(m); AdapterFixture host;
        auto transport=[&](const na_command_packet& p,na_command_reply& r) { return host.exchange(p,r); };
        auto observed=adapter.transact(request,ctx,transport);
        expect(observed.status==NA_OK && observed.value.observation.state_count==3);
        expect(observed.value.observation.state[0].value.integer==41 && host.value()==41 && host.effects()==0);
        expect(observed.value.observation.state[1].value.vector.x==1 && observed.value.observation.permissions==NA_PLAYER);
        ctx.observation_sequence=observed.value.observation.sequence;
        request.operation=NA_ADAPTER_EXECUTE; request.request_id=2; request.action.struct_size=sizeof(request.action); request.action.protocol={1,0,0,0}; request.action.identity=ctx.identity;
        request.action.action_id=100; request.action.observation_sequence=ctx.observation_sequence; request.action.deadline_monotonic_ns=request.deadline_monotonic_ns;
        std::strcpy(request.action.capability,"counter.change"); request.action.parameter_count=3;
        std::strcpy(request.action.parameters[0].name,"delta"); request.action.parameters[0].value.kind=NA_INT; request.action.parameters[0].value.integer=1;
        std::strcpy(request.action.parameters[1].name,"note"); request.action.parameters[1].value.kind=NA_TEXT; std::strcpy(request.action.parameters[1].value.text,"a \"quoted\"; $(whoami) & literal");
        std::strcpy(request.action.parameters[2].name,"position"); request.action.parameters[2].value.kind=NA_VECTOR3; request.action.parameters[2].value.vector={2,3,4};
        auto changed=adapter.transact(request,ctx,transport); expect(changed.status==NA_OK && changed.value.outcome_known==1 && host.value()==42 && host.effects()==1);
        request.request_id=30; request.action.action_id=102;
        na_command_packet packet{}; packet.struct_size=sizeof(packet); expect(na_adapter_prepare(&m,&request,&ctx,&packet)==NA_OK);
        expect(std::strcmp(packet.parameters[0].name,"amount")==0 && packet.parameters[2].value.vector.x==200);
        std::stringstream encoded; native_agent_c::write_packet(encoded,packet); na_command_packet decoded{}; expect(native_agent_c::read_packet(encoded,decoded));
        expect(std::strcmp(decoded.parameters[1].value.text,request.action.parameters[1].value.text)==0);
        na_command_reply wire_reply{}; host.exchange(decoded,wire_reply); std::stringstream wire; native_agent_c::write_reply(wire,wire_reply); na_command_reply read{}; expect(native_agent_c::read_reply(wire,read) && read.action_id==102);
        request.operation=NA_ADAPTER_OBSERVE; request.request_id=3;
        observed=adapter.transact(request,ctx,transport); expect(observed.status==NA_OK && std::strcmp(observed.value.observation.state[2].value.text,"a \"quoted\"; $(whoami) & literal")==0);
        request.operation=NA_ADAPTER_EXECUTE; request.request_id=4; request.action.action_id=101;
        auto lost=adapter.transact(request,ctx,[&](const auto& p,auto& r) -> na_status { host.exchange(p,r); return NA_DEADLINE_EXCEEDED; });
        expect(lost.status==NA_DEADLINE_EXCEEDED && lost.value.state==NA_OUTCOME_UNKNOWN && !lost.value.outcome_known);
        const auto effects=host.effects(); request.operation=NA_ADAPTER_QUERY; request.request_id=5;
        auto reconciled=adapter.transact(request,ctx,transport); expect(reconciled.status==NA_OK && reconciled.value.outcome_known && host.effects()==effects);
        request.operation=NA_ADAPTER_CANCEL; expect(adapter.transact(request,ctx,transport).status==NA_UNSUPPORTED && host.effects()==effects);
        request.operation=NA_ADAPTER_EXECUTE;
        auto wrong=ctx; ++wrong.identity.world_generation; expect(adapter.transact(request,wrong,transport).status==NA_STALE_WORLD && host.effects()==effects);
        wrong=ctx; wrong.granted_permissions=NA_TEAM; expect(adapter.transact(request,wrong,transport).status==NA_PERMISSION_DENIED && host.effects()==effects);
        wrong=ctx; wrong.now_monotonic_ns=request.deadline_monotonic_ns; expect(adapter.transact(request,wrong,transport).status==NA_DEADLINE_EXCEEDED && host.effects()==effects);
        request.action.parameters[0].value.integer=11; expect(adapter.transact(request,ctx,transport).status==NA_INVALID_ARGUMENT && host.effects()==effects); request.action.parameters[0].value.integer=1;
        expect(na_adapter_prepare(&m,&request,&ctx,&packet)==NA_OK); wire_reply={}; wire_reply.struct_size=sizeof(wire_reply); wire_reply.identity=packet.identity; wire_reply.request_id=packet.request_id+1; wire_reply.action_id=packet.action_id; wire_reply.confirmed=1; wire_reply.state=NA_SUCCEEDED;
        na_adapter_response response{}; response.struct_size=sizeof(response); expect(na_adapter_complete(&m,&packet,&wire_reply,&ctx,&response)==NA_INVALID_ARGUMENT && response.state==NA_OUTCOME_UNKNOWN);
        std::stringstream bad("NAP1 zz\n"); expect(!native_agent_c::read_packet(bad,decoded));
        na_command_reply sentinel{}; sentinel.struct_size=sizeof(sentinel); sentinel.request_id=123; sentinel.state=NA_CANCELLED; const auto unchanged=sentinel;
        std::string corrupt(sizeof(sentinel)*2,'0'); corrupt[corrupt.size()/2]='z';
        std::stringstream malformed("NAR1 "+corrupt+"\n"); expect(!native_agent_c::read_reply(malformed,sentinel) && std::memcmp(&sentinel,&unchanged,sizeof(sentinel))==0);
        std::stringstream broken_input("NAR1 "+corrupt+"\n"),attempted_output;
        native_agent_c::MessageTransport broken(broken_input,attempted_output);
        expect(broken(packet,sentinel)==NA_INTERNAL_ERROR && std::memcmp(&sentinel,&unchanged,sizeof(sentinel))==0);
        const auto written=attempted_output.str().size(); expect(broken(packet,sentinel)==NA_INTERNAL_ERROR && attempted_output.str().size()==written);
        std::stringstream no_output,unused_input; no_output.setstate(std::ios::badbit); native_agent_c::MessageTransport unwritable(unused_input,no_output); expect(unwritable(packet,sentinel)==NA_INTERNAL_ERROR);
        std::stringstream persistent_input("NAR1 "+corrupt+"\n"),persistent_output;
        native_agent_c::MessageTransport persistent(persistent_input,persistent_output);
        auto another=request; another.request_id=900; another.action.action_id=900;
        expect(adapter.transact(another,ctx,persistent).status==NA_INTERNAL_ERROR);
        const auto first_write=persistent_output.str().size(); another.request_id=901; another.action.action_id=901;
        expect(adapter.transact(another,ctx,persistent).status==NA_INTERNAL_ERROR && persistent_output.str().size()==first_write);
        std::cout<<checks<<" adapter cases passed; real in-memory state changes, mappings, permissions, gaps and unknown-result reconciliation\n";
        return 0;
    } catch(const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
}
