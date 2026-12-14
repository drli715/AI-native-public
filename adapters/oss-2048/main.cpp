#include "adapter.hpp"
#include "game.hpp"
#include <iostream>
int main(int argc,char** argv) {
    oss2048::prime(); oss2048::game_srand(20261019); oss2048::Game game;
    if(argc==2&&std::string(argv[1])=="--manifest") { const auto c=oss2048::config(); std::cout.write("NAM1",4); const auto size=static_cast<std::uint32_t>(sizeof(c.manifest)); std::cout.write(reinterpret_cast<const char*>(&size),4); std::cout.write(reinterpret_cast<const char*>(&c.manifest),sizeof(c.manifest)); return 0; }
    while(std::cin.peek()!=std::char_traits<char>::eof()) {
        na_command_packet packet{}; if(!native_agent_c::read_packet(std::cin,packet)) return 2;
        na_command_reply reply{};
        if(packet.identity.host_id!=1||packet.identity.instance_id!=2||packet.identity.world_generation!=3) { reply.struct_size=sizeof(reply); reply.transport_status=NA_STALE_WORLD; }
        else reply.transport_status=game.exchange(packet,reply);
        native_agent_c::write_reply(std::cout,reply); if(!std::cout) return 3;
    }
    return 0;
}
