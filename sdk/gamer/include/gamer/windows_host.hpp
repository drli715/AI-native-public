#pragma once
#define NOMINMAX
#include <windows.h>
#include <native_agent/adapter.hpp>
#include <gamer/kit.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>
namespace gamer {
namespace fs=std::filesystem;
inline std::string quote(const std::string& s) {
    std::string out="\"";for(unsigned char c:s) { if(c=='"'||c=='\\') { out+='\\';out+=c; }else if(c=='\n') out+="\\n";else if(c=='\r') out+="\\r";else if(c=='\t') out+="\\t";else if(c<32) throw std::runtime_error("control character");else out+=c; }return out+'"';
}
inline void write(const fs::path& p,const std::string& text) { std::ofstream f(p,std::ios::binary);f<<text;if(!f) throw std::runtime_error("output write: "+p.u8string()); }
inline std::string read(const fs::path& p) { std::ifstream f(p,std::ios::binary);if(!f) throw std::runtime_error("input read: "+p.u8string());std::string s((std::istreambuf_iterator<char>(f)),{});if(s.size()>16*1024*1024) throw std::runtime_error("input too large");return s; }
inline std::uint64_t hash(const std::string& s) { std::uint64_t n=1469598103934665603ULL;for(unsigned char c:s) n=(n^c)*1099511628211ULL;return n; }
inline void durable(const fs::path& p,const std::string& data) {
    const auto temp=fs::path(p.wstring()+L".tmp");HANDLE h=CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE) throw std::runtime_error("checkpoint create");
    DWORD n=0;bool ok=WriteFile(h,data.data(),static_cast<DWORD>(data.size()),&n,nullptr)&&n==data.size()&&FlushFileBuffers(h);CloseHandle(h);
    if(!ok||!MoveFileExW(temp.c_str(),p.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) throw std::runtime_error("checkpoint commit");
}
inline std::wstring wquote(const std::wstring& s) {
    std::wstring out=L"\"";unsigned back=0;
    for(wchar_t c:s) { if(c==L'\\') ++back;else { out.append(c==L'"'?2*back+1:back,L'\\');out+=c;back=0; } }
    out.append(2*back,L'\\');return out+L'"';
}
struct Handle {
    HANDLE value=nullptr;Handle()=default;explicit Handle(HANDLE v):value(v) {}
    ~Handle() { reset(); }Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
    void reset(HANDLE v=nullptr) { if(value&&value!=INVALID_HANDLE_VALUE) CloseHandle(value);value=v; }
    operator HANDLE() const { return value; }
};
struct Timeout:std::runtime_error { Timeout():std::runtime_error("host response deadline; outcome_unknown, no resend") {} };
class WindowsHost final:public HostDriver {
    Handle reader,writer,process,job;std::string pending;std::ofstream protocol;fs::path dir;unsigned timeout=3000;bool killed=false;
    std::string line() {
        const auto until=GetTickCount64()+timeout;
        while(GetTickCount64()<until) {
            auto end=pending.find('\n');if(end!=std::string::npos) { auto out=pending.substr(0,end);pending.erase(0,end+1);if(!out.empty()&&out.back()=='\r') out.pop_back();return out; }
            DWORD available=0;if(!PeekNamedPipe(reader,nullptr,0,nullptr,&available,nullptr)) throw std::runtime_error("host disconnected");
            if(!available) { Sleep(1);continue; }char buf[8192];DWORD n=0;
            if(!ReadFile(reader,buf,std::min<DWORD>(available,sizeof(buf)),&n,nullptr)||!n) throw std::runtime_error("host read");
            pending.append(buf,n);if(pending.size()>65536) throw std::runtime_error("host frame exceeds bound");
        }throw Timeout();
    }
public:
    WindowsHost(const fs::path& executable,const std::vector<std::wstring>& args,const fs::path& output):dir(output) {
        fs::create_directories(dir);protocol.open(dir/"protocol.jsonl",std::ios::binary);
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};Handle childIn,childOut,error;
        if(!CreatePipe(&childIn.value,&writer.value,&sa,0)||!CreatePipe(&reader.value,&childOut.value,&sa,0)) throw std::runtime_error("create pipe");
        SetHandleInformation(writer,HANDLE_FLAG_INHERIT,0);SetHandleInformation(reader,HANDLE_FLAG_INHERIT,0);
        error.reset(CreateFileW((dir/"host.stderr.log").c_str(),GENERIC_WRITE,FILE_SHARE_READ,&sa,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr));if(error.value==INVALID_HANDLE_VALUE) throw std::runtime_error("stderr open");
        STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;si.StartupInfo.hStdInput=childIn;si.StartupInfo.hStdOutput=childOut;si.StartupInfo.hStdError=error;
        SIZE_T bytes=0;InitializeProcThreadAttributeList(nullptr,1,0,&bytes);std::vector<unsigned char> storage(bytes);si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if(!InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&bytes)) throw std::runtime_error("attribute list");
        HANDLE allowed[]={childIn,childOut,error};
        if(!UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,allowed,sizeof(allowed),nullptr,nullptr)) { DeleteProcThreadAttributeList(si.lpAttributeList);throw std::runtime_error("handle list"); }
        job.reset(CreateJobObjectW(nullptr,nullptr));JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if(!job.value||!SetInformationJobObject(job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) { DeleteProcThreadAttributeList(si.lpAttributeList);throw std::runtime_error("job create"); }
        const auto exe=fs::absolute(executable);std::wstring command=wquote(exe.wstring());for(const auto& a:args) command+=L" "+wquote(a);
        PROCESS_INFORMATION pi{};bool ok=CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW|CREATE_SUSPENDED,nullptr,exe.parent_path().c_str(),&si.StartupInfo,&pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);if(!ok) throw std::runtime_error("host launch "+std::to_string(GetLastError()));
        process.reset(pi.hProcess);Handle thread(pi.hThread);
        if(!AssignProcessToJobObject(job,process)) { TerminateProcess(process,4);throw std::runtime_error("job assign"); }ResumeThread(thread);
        write(dir/"launch.json","{\"executable\":"+quote(exe.u8string())+",\"pid\":"+std::to_string(pi.dwProcessId)+",\"started_monotonic_ms\":"+std::to_string(GetTickCount64())+",\"restricted_inherited_handles\":3,\"kill_on_controller_exit\":true}\n");
    }
    ~WindowsHost() {
        writer.reset();if(process.value) { if(WaitForSingleObject(process,2000)!=WAIT_OBJECT_0) { killed=true;TerminateJobObject(job,4);WaitForSingleObject(process,2000); }DWORD code=0;GetExitCodeProcess(process,&code);
            try { write(dir/"process.json","{\"exited\":"+std::string(code!=STILL_ACTIVE?"true":"false")+",\"exit_code\":"+std::to_string(code)+",\"ended_monotonic_ms\":"+std::to_string(GetTickCount64())+",\"forced\":"+(killed?"true":"false")+"}\n"); }catch(...) {} }
    }
    void request_timeout(unsigned ms) { timeout=ms; }
    na_adapter_manifest discover() override {
        const auto raw=line();protocol<<"{\"event\":\"discovery\",\"frame\":"<<quote(raw)<<"}\n";protocol.flush();
        na_adapter_manifest m{};std::istringstream s(raw+"\n");
        // NAD1 is larger than the ordinary NAP1 frame reader's bound.
        if(raw.size()!=5+2*sizeof(m)||raw.compare(0,5,"NAD1 ")) throw std::runtime_error("bad live discovery");
        auto digit=[](char c)->unsigned { if(c>='0'&&c<='9') return c-'0';if(c>='a'&&c<='f') return c-'a'+10;throw std::runtime_error("bad discovery hex"); };
        auto* bytes=reinterpret_cast<unsigned char*>(&m);for(std::size_t i=0;i<sizeof(m);++i) bytes[i]=16*digit(raw[5+2*i])+digit(raw[6+2*i]);return m;
    }
    na_command_reply exchange(const na_command_packet& p) override {
        const auto data="NAP1 "+native_agent_c::packet_hex(&p,sizeof(p))+"\n";protocol<<"{\"event\":\"request\",\"frame\":"<<quote(data.substr(0,data.size()-1))<<"}\n";protocol.flush();DWORD n=0;
        if(!WriteFile(writer,data.data(),static_cast<DWORD>(data.size()),&n,nullptr)||n!=data.size()) throw std::runtime_error("host write");
        const auto raw=line();protocol<<"{\"event\":\"reply\",\"frame\":"<<quote(raw)<<"}\n";protocol.flush();std::istringstream s(raw+"\n");na_command_reply r{};if(!native_agent_c::read_reply(s,r)) throw std::runtime_error("bad host reply");return r;
    }
};
}
