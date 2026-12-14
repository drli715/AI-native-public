#include "wire.hpp"
#include "fixture.hpp"
// Independent authoritative native host. It never loads controller checkpoints.
int main(){try{AdapterFixture host;na_command_packet pending{};bool running=false;std::string line;
    std::cout<<"READY"<<std::endl;
    while(std::getline(std::cin,line)){
        if(line=="quit")return 0;
        if(line=="stats"){std::cout<<"{\"effects\":"<<host.effects()<<",\"value\":"<<host.value()<<",\"running\":"<<(running?1:0)<<"}"<<std::endl;continue;}
        if(line=="finish"){if(!running)throw std::runtime_error("no running action");na_command_reply reply{};native_agent_c::check(host.exchange(pending,reply));running=false;std::cout<<"FINISHED"<<std::endl;continue;}
        const bool begin=line.rfind("begin ",0)==0;const auto offset=begin?6u:7u;if(!begin&&line.rfind("packet ",0)!=0)throw std::runtime_error("unknown host operation");
        auto packet=recovery_unhex<na_command_packet>(line.substr(offset));na_command_reply reply{};
        if(begin){if(running)throw std::runtime_error("already running");pending=packet;running=true;reply.struct_size=sizeof(reply);reply.identity=packet.identity;reply.request_id=packet.request_id;reply.action_id=packet.action_id;reply.state=NA_RUNNING;reply.confirmed=1;}
        else native_agent_c::check(host.exchange(packet,reply));
        std::cout<<"REPLY "<<recovery_hex(reply)<<std::endl;
    }return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}}
