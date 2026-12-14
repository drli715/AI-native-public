#include "fixture.hpp"
#include <iostream>
#include <thread>
#include <charconv>
int main(int argc,char** argv) {
    bool drop=false,stall=false; std::uint64_t world=3,host=1,instance=2; std::int64_t initial=41;
    for(int i=1;i<argc;++i) {
        const std::string arg=argv[i];
        if(arg=="--drop-once") drop=true;
        else if(arg=="--stall") stall=true;
        else if(arg=="--world-4") world=4;
        else {
            const auto equal=arg.find('='); if(equal==std::string::npos) return 2;
            const auto key=arg.substr(0,equal); const auto value=arg.substr(equal+1);
            if(key=="--initial-value") { auto r=std::from_chars(value.data(),value.data()+value.size(),initial); if(r.ec!=std::errc{} || r.ptr!=value.data()+value.size()) return 2; }
            else {
                std::uint64_t parsed=0; auto r=std::from_chars(value.data(),value.data()+value.size(),parsed); if(r.ec!=std::errc{} || r.ptr!=value.data()+value.size() || !parsed) return 2;
                if(key=="--host-id") host=parsed;
                else if(key=="--instance-id") instance=parsed;
                else if(key=="--world-generation") world=parsed;
                else return 2;
            }
        }
    }
    AdapterFixture fixture(world,host,instance,initial);
    while(std::cin.peek()!=std::char_traits<char>::eof()) {
        na_command_packet packet{};
        if(!native_agent_c::read_packet(std::cin,packet)) return 2;
        if(stall) std::this_thread::sleep_for(std::chrono::seconds(30));
        na_command_reply reply{}; reply.transport_status=fixture.exchange(packet,reply);
        if(drop && packet.operation==NA_ADAPTER_EXECUTE) { drop=false; continue; }
        native_agent_c::write_reply(std::cout,reply);
    }
    return 0;
}
