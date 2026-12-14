#pragma once
#include "native_agent.hpp"
#include <native_agent/adapter.h>
#include <istream>
#include <ostream>
#include <string>
#include <cstring>
#include <cstdint>
namespace native_agent_c {
struct AdapterResult { na_status status; na_adapter_response value; };
class CommandAdapter final {
public:
    explicit CommandAdapter(const na_adapter_manifest& manifest):manifest_(manifest) {
        na_adapter_report report{}; report.struct_size=sizeof(report);
        check(na_adapter_preflight(&manifest_,0,&report));
    }
    const na_adapter_manifest& manifest() const noexcept { return manifest_; }
    void add_mapping(const na_command_mapping& mapping) { check(na_adapter_add_mapping(&manifest_,&mapping)); }
    template<class Exchange> AdapterResult transact(const na_adapter_request& request,const na_validation_context& context,Exchange&& exchange) const {
        AdapterResult result{}; result.value.struct_size=sizeof(result.value); result.value.state=NA_OUTCOME_UNKNOWN;
        na_command_packet packet{}; packet.struct_size=sizeof(packet);
        result.status=na_adapter_prepare(&manifest_,&request,&context,&packet);
        if(result.status!=NA_OK) return result;
        na_command_reply reply{}; reply.struct_size=sizeof(reply);
        try { reply.transport_status=exchange(packet,reply); }
        catch(...) { reply={}; reply.struct_size=sizeof(reply); reply.transport_status=NA_INTERNAL_ERROR; }
        auto latest=context;
        na_monotonic_ns(&latest.now_monotonic_ns);
        result.status=na_adapter_complete(&manifest_,&packet,&reply,&latest,&result.value);
        return result;
    }
private:
    na_adapter_manifest manifest_;
};
inline std::string packet_hex(const void* data,std::size_t size) {
    const auto bytes=static_cast<const unsigned char*>(data); static constexpr char digits[]="0123456789abcdef";
    std::string result(size*2,'0');
    for(std::size_t i=0;i<size;++i) { result[i*2]=digits[bytes[i]>>4]; result[i*2+1]=digits[bytes[i]&15]; }
    return result;
}
inline bool read_hex(std::istream& input,const char* prefix,void* data,std::size_t size) {
    std::string line; line.reserve(size*2+8); char c=0;
    while(input.get(c) && c!='\n') { if(line.size()==16384) return false; line+=c; }
    if(!line.empty() && line.back()=='\r') line.pop_back();
    const std::string tag=std::string(prefix)+" ";
    if(line.size()!=tag.size()+size*2 || line.compare(0,tag.size(),tag)!=0) return false;
    std::string decoded(size,'\0'); auto bytes=reinterpret_cast<unsigned char*>(decoded.data());
    auto digit=[](char ch)->int { if(ch>='0' && ch<='9') return ch-'0'; if(ch>='a' && ch<='f') return ch-'a'+10; if(ch>='A' && ch<='F') return ch-'A'+10; return -1; };
    for(std::size_t i=0;i<size;++i) { auto a=digit(line[tag.size()+i*2]),b=digit(line[tag.size()+i*2+1]); if(a<0 || b<0) return false; bytes[i]=static_cast<unsigned char>(a*16+b); }
    std::memcpy(data,decoded.data(),size); return true;
}
inline void write_packet(std::ostream& output,const na_command_packet& packet) { output<<"NAP1 "<<packet_hex(&packet,sizeof(packet))<<'\n'; output.flush(); }
inline bool read_packet(std::istream& input,na_command_packet& packet) { return read_hex(input,"NAP1",&packet,sizeof(packet)); }
inline void write_reply(std::ostream& output,const na_command_reply& reply) { output<<"NAR1 "<<packet_hex(&reply,sizeof(reply))<<'\n'; output.flush(); }
inline bool read_reply(std::istream& input,na_command_reply& reply) { return read_hex(input,"NAR1",&reply,sizeof(reply)); }
class MessageTransport final {
public:
    MessageTransport(std::istream& from_host,std::ostream& to_host):input_(from_host),output_(to_host) {}
    MessageTransport(const MessageTransport&)=delete;
    MessageTransport& operator=(const MessageTransport&)=delete;
    na_status operator()(const na_command_packet& packet,na_command_reply& reply) {
        if(!healthy_) return NA_INTERNAL_ERROR;
        try {
            write_packet(output_,packet);
            if(output_ && read_reply(input_,reply)) return NA_OK;
        } catch(...) {}
        healthy_=false; return NA_INTERNAL_ERROR;
    }
private:
    std::istream& input_;
    std::ostream& output_;
    bool healthy_=true;
};
inline na_adapter_manifest read_manifest(std::istream& input) {
    char magic[4]{}; std::uint32_t size=0; input.read(magic,4); input.read(reinterpret_cast<char*>(&size),4);
    if(!input || std::memcmp(magic,"NAM1",4)!=0 || size!=sizeof(na_adapter_manifest)) throw std::invalid_argument("incompatible NAM1 manifest");
    na_adapter_manifest manifest{}; input.read(reinterpret_cast<char*>(&manifest),sizeof(manifest));
    if(!input || input.peek()!=std::char_traits<char>::eof()) throw std::invalid_argument("truncated or trailing manifest bytes");
    na_adapter_report report{}; report.struct_size=sizeof(report); check(na_adapter_preflight(&manifest,0,&report)); return manifest;
}
}
