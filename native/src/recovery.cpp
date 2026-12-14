#include "recovery_internal.hpp"
#include "learning_snapshot.hpp"
#include "native_agent/learning.h"
#ifdef NA_WITH_COOPERATION
#include "cooperation.hpp"
#endif
#include <algorithm>
#include <filesystem>
#include <limits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
namespace native_agent::detail {
namespace {
using snapshot::Bytes;
struct File {
#ifdef _WIN32
    HANDLE handle=INVALID_HANDLE_VALUE;
    bool open(const std::filesystem::path& p,bool create,bool exclusive=true){handle=CreateFileW(p.c_str(),GENERIC_READ|GENERIC_WRITE,exclusive?0:FILE_SHARE_READ,nullptr,create?OPEN_ALWAYS:OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);return handle!=INVALID_HANDLE_VALUE;}
    ~File(){if(handle!=INVALID_HANDLE_VALUE)CloseHandle(handle);}
    std::uint64_t size(){LARGE_INTEGER n{};if(!GetFileSizeEx(handle,&n))throw snapshot::Invalid{NA_IO_ERROR};return static_cast<std::uint64_t>(n.QuadPart);}
    void seek(std::uint64_t n){LARGE_INTEGER p{};p.QuadPart=static_cast<LONGLONG>(n);if(!SetFilePointerEx(handle,p,nullptr,FILE_BEGIN))throw snapshot::Invalid{NA_IO_ERROR};}
    bool read(void* p,std::uint32_t n){DWORD got=0;return ReadFile(handle,p,n,&got,nullptr)&&got==n;}
    bool write(const void* p,std::uint32_t n){DWORD got=0;return WriteFile(handle,p,n,&got,nullptr)&&got==n;}
    bool flush(){return FlushFileBuffers(handle)!=0;}
    bool truncate(){return SetEndOfFile(handle)!=0;}
#else
    int handle=-1;
    bool open(const std::filesystem::path& p,bool create,bool exclusive=true){handle=::open(p.c_str(),O_RDWR|(create?O_CREAT:0),0600);return handle>=0&&(!exclusive||flock(handle,LOCK_EX|LOCK_NB)==0);}
    ~File(){if(handle>=0)::close(handle);}
    std::uint64_t size(){auto n=lseek(handle,0,SEEK_END);if(n<0)throw snapshot::Invalid{NA_IO_ERROR};return static_cast<std::uint64_t>(n);}
    void seek(std::uint64_t n){if(lseek(handle,static_cast<off_t>(n),SEEK_SET)<0)throw snapshot::Invalid{NA_IO_ERROR};}
    bool read(void* p,std::uint32_t n){return ::read(handle,p,n)==static_cast<ssize_t>(n);}
    bool write(const void* p,std::uint32_t n){return ::write(handle,p,n)==static_cast<ssize_t>(n);}
    bool flush(){return fsync(handle)==0;}
    bool truncate(){return ftruncate(handle,lseek(handle,0,SEEK_CUR))==0;}
#endif
};
struct Header { std::uint32_t magic=0x3252414e,version=2,header_bytes=sizeof(Header),payload_bytes=0;std::uint64_t generation=0,checksum=0,header_checksum=0; };
static_assert(sizeof(Header)==40);
struct State {
    std::uint64_t generation=0,action_used=0,model_used=0,cost_used=0,restores=0;
    std::uint64_t action_limit=0,model_limit=0,cost_limit=0;
    na_recovery_charge last_charge{};
    std::uint32_t dropped=0,released=0;
    Bytes life,weights,cooperation;
};
Bytes encode(const State& s) {
    snapshot::Writer w;w.pod(s.action_limit);w.pod(s.model_limit);w.pod(s.cost_limit);w.pod(s.action_used);w.pod(s.model_used);w.pod(s.cost_used);w.pod(s.last_charge);w.pod(s.dropped);w.pod(s.released);w.blob(s.life);w.blob(s.weights);w.blob(s.cooperation);w.pod(s.restores);return std::move(w.bytes);
}
State decode(const Bytes& bytes,const Header& header) {
    State s;s.generation=header.generation;snapshot::Reader r{bytes};s.action_limit=r.pod<std::uint64_t>();s.model_limit=r.pod<std::uint64_t>();s.cost_limit=r.pod<std::uint64_t>();s.action_used=r.pod<std::uint64_t>();s.model_used=r.pod<std::uint64_t>();s.cost_used=r.pod<std::uint64_t>();s.last_charge=r.pod<na_recovery_charge>();s.dropped=r.pod<std::uint32_t>();s.released=r.pod<std::uint32_t>();s.life=r.blob();s.weights=r.blob();s.cooperation=r.blob();
    // V1 already stores all budget ceilings/debits and stable action identities.
    // V2 adds a restore counter; migration never invents a new budget allowance.
    if(header.version==2)s.restores=r.pod<std::uint64_t>();
    r.end();
    if(s.action_used>s.action_limit||s.model_used>s.model_limit||s.cost_used>s.cost_limit||s.life.empty())throw snapshot::Invalid{NA_CORRUPT_DATA};
    return s;
}
Bytes record(const State& state) {
    auto payload=encode(state);Header h;h.generation=state.generation;h.payload_bytes=static_cast<std::uint32_t>(payload.size());h.header_checksum=snapshot::hash(&h,sizeof(h));snapshot::Writer w;w.pod(h);w.bytes.insert(w.bytes.end(),payload.begin(),payload.end());h.checksum=snapshot::hash(w.bytes.data(),w.bytes.size());std::memcpy(w.bytes.data(),&h,sizeof(h));return std::move(w.bytes);
}
bool replace(const std::filesystem::path& from,const std::filesystem::path& to) {
#ifdef _WIN32
    return MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
#else
    std::error_code e;std::filesystem::rename(from,to,e);if(e)return false;int d=::open(to.parent_path().c_str(),O_RDONLY);if(d<0)return false;const bool ok=fsync(d)==0;::close(d);return ok;
#endif
}
}
struct Recovery::Impl {
    na_recovery_config config;std::filesystem::path directory;File journal;State saved;
    bool ready=true,restored=false;na_status health=NA_OK;na_handle weights=0;
    std::vector<na_recovery_agent> agents;std::vector<na_handle> actions;
    explicit Impl(const na_recovery_config& c):config(c) {
        if(c.struct_size!=sizeof(c)||c.reserved0||c.reserved1||!std::memchr(c.directory,0,sizeof(c.directory))||!c.directory[0]||c.journal_bytes_max<4194304||c.journal_bytes_max>16777216||!c.action_limit)throw snapshot::Invalid{NA_INVALID_ARGUMENT};
        directory=std::filesystem::u8path(c.directory);if(!directory.is_absolute())throw snapshot::Invalid{NA_INVALID_ARGUMENT};std::filesystem::create_directories(directory);
        if(!journal.open(directory/"recovery.nar",true))throw snapshot::Invalid{NA_BUSY};
        const auto marker=directory/"recovery.present";
        const bool committed_before=std::filesystem::exists(marker);
        if(committed_before){File f;std::uint64_t value=0;if(!f.open(marker,false,false)||f.size()!=8)throw snapshot::Invalid{NA_CORRUPT_DATA};f.seek(0);if(!f.read(&value,8)||value!=0x444553553252414eULL)throw snapshot::Invalid{NA_CORRUPT_DATA};}
        saved.action_limit=c.action_limit;saved.model_limit=c.model_request_limit;saved.cost_limit=c.cost_limit_micro_cny;
        const auto checkpoint=directory/"recovery.nac";
        if(std::filesystem::exists(checkpoint)){File f;if(!f.open(checkpoint,false,false))throw snapshot::Invalid{NA_IO_ERROR};load(f,false);}
        load(journal,true);
        if(committed_before&&!saved.generation)throw snapshot::Invalid{NA_CORRUPT_DATA};
        if(saved.action_limit!=c.action_limit||saved.model_limit!=c.model_request_limit||saved.cost_limit!=c.cost_limit_micro_cny)throw snapshot::Invalid{NA_CONFLICT};
        ready=saved.generation==0;
    }
    void load(File& file,bool tail) {
        const auto size=file.size();if(size>config.journal_bytes_max)throw snapshot::Invalid{NA_CAPACITY_EXCEEDED};std::uint64_t position=0,previous=0;file.seek(0);
        if(!tail&&!size)throw snapshot::Invalid{NA_CORRUPT_DATA};
        while(position<size){
            if(size-position<sizeof(Header)){if(!tail)throw snapshot::Invalid{NA_CORRUPT_DATA};file.seek(position);if(!file.truncate()||!file.flush())throw snapshot::Invalid{NA_IO_ERROR};break;}
            Header h;if(!file.read(&h,sizeof(h)))throw snapshot::Invalid{NA_IO_ERROR};
            auto checked=h;checked.checksum=0;checked.header_checksum=0;
            if(h.header_checksum!=snapshot::hash(&checked,sizeof(checked)))throw snapshot::Invalid{NA_CORRUPT_DATA};
            if(h.magic!=0x3252414e||h.header_bytes!=sizeof(h)||!h.generation||h.payload_bytes>2097152)throw snapshot::Invalid{NA_CORRUPT_DATA};
            if(h.version!=1&&h.version!=2)throw snapshot::Invalid{NA_UNSUPPORTED_VERSION};
            if(tail&&!previous&&!saved.generation&&h.generation!=1)throw snapshot::Invalid{NA_CORRUPT_DATA};
            if(h.payload_bytes>size-position-sizeof(h)){if(!tail)throw snapshot::Invalid{NA_CORRUPT_DATA};file.seek(position);if(!file.truncate()||!file.flush())throw snapshot::Invalid{NA_IO_ERROR};break;}
            Bytes payload(h.payload_bytes);if(!file.read(payload.data(),h.payload_bytes))throw snapshot::Invalid{NA_IO_ERROR};const auto sum=h.checksum;h.checksum=0;snapshot::Writer w;w.pod(h);w.bytes.insert(w.bytes.end(),payload.begin(),payload.end());if(sum!=snapshot::hash(w.bytes.data(),w.bytes.size()))throw snapshot::Invalid{NA_CORRUPT_DATA};
            if(previous&&h.generation!=previous+1)throw snapshot::Invalid{NA_CORRUPT_DATA};
            previous=h.generation;
            if(h.generation>saved.generation){if(saved.generation&&h.generation!=saved.generation+1)throw snapshot::Invalid{NA_CORRUPT_DATA};saved=decode(payload,h);}
            position+=sizeof(h)+h.payload_bytes;
            if(!tail&&position!=size)throw snapshot::Invalid{NA_CORRUPT_DATA};
        }
        file.seek(file.size());
    }
    na_status persist(State candidate) {
        if(health)return health;
        if(saved.generation==UINT64_MAX)return NA_CAPACITY_EXCEEDED;
        candidate.generation=saved.generation+1;auto bytes=record(candidate);
        const auto size=journal.size();if(bytes.size()>config.journal_bytes_max-size)return NA_CAPACITY_EXCEEDED;
        if(!saved.generation){File marker;const std::uint64_t value=0x444553553252414eULL;if(!marker.open(directory/"recovery.present",true)||!marker.write(&value,8)||!marker.flush()){health=NA_IO_ERROR;return health;}}
        journal.seek(size);if(!journal.write(bytes.data(),static_cast<std::uint32_t>(bytes.size()))||!journal.flush()){health=NA_IO_ERROR;return health;}
        saved=std::move(candidate);return NA_OK;
    }
    na_status capture(Lifecycle& l,Cooperation* coop,na_handle host,na_handle weight,State& state) {
        auto rc=l.save_host(host,state.life);if(rc)return rc;rc=learning::save_weights(weight,state.weights);if(rc)return rc;
#ifdef NA_WITH_COOPERATION
        if(coop){rc=coop->save(l,host,state.cooperation);if(rc)return rc;}else state.cooperation.clear();
#else
        (void)coop;state.cooperation.clear();
#endif
        return NA_OK;
    }
};
Recovery::Recovery(const na_recovery_config& c):impl_(std::make_unique<Impl>(c)){}
Recovery::~Recovery()=default;
std::size_t Recovery::storage_bytes()const noexcept{return sizeof(Impl)+impl_->saved.life.capacity()+impl_->saved.weights.capacity()+impl_->saved.cooperation.capacity();}
na_status Recovery::commit(Lifecycle& l,Cooperation* c,na_handle h,na_handle weights,std::uint64_t expected) {
    auto& p=*impl_;if(!p.ready)return NA_BUSY;if(expected!=p.saved.generation)return NA_CONFLICT;State s=p.saved;auto rc=p.capture(l,c,h,weights,s);if(rc)return rc;rc=p.persist(std::move(s));if(!rc)p.weights=weights;return rc;
}
na_status Recovery::restore(Lifecycle& l,Cooperation* c,na_handle h,na_handle& weights) {
    auto& p=*impl_;weights=0;if(p.health)return p.health;if(p.ready)return p.saved.generation?static_cast<na_status>(NA_CONFLICT):static_cast<na_status>(NA_NOT_FOUND);
    auto rc=learning::restore_weights(p.saved.weights,weights);if(rc)return rc;
    auto cleanup_weights=[&]{if(weights)na_weights_close(weights);weights=0;};
    try{rc=l.restore_host(h,p.saved.life,p.agents,p.actions);}catch(...){cleanup_weights();throw;}
    if(rc){cleanup_weights();return rc;}
    bool cooperation_created=false;
    auto cleanup=[&]{
#ifdef NA_WITH_COOPERATION
        if(cooperation_created&&c)c->close(l,h);
#else
        (void)cooperation_created;
#endif
        for(auto a:p.actions)l.action_release(a);
        for(auto& a:p.agents)l.session_destroy(a.session);
        p.agents.clear();p.actions.clear();cleanup_weights();};
    struct Guard {decltype(cleanup)& clean;bool done=false;~Guard(){if(!done)clean();}} guard{cleanup};
    State s=p.saved;if(s.restores==UINT64_MAX)return NA_CAPACITY_EXCEEDED;++s.restores;std::uint32_t dropped=0,released=0;
#ifdef NA_WITH_COOPERATION
    if(!s.cooperation.empty()&&!c)return NA_UNSUPPORTED;
    if(c){rc=c->restore(l,h,s.cooperation,dropped,released);if(rc)return rc;cooperation_created=!s.cooperation.empty();}
#else
    if(!s.cooperation.empty())return NA_UNSUPPORTED;
    (void)c;
#endif
    s.dropped=dropped;s.released=released;rc=p.capture(l,c,h,weights,s);if(!rc)rc=p.persist(std::move(s));
    if(rc)return rc;
    p.weights=weights;p.ready=true;p.restored=true;guard.done=true;return NA_OK;
}
na_status Recovery::charge(Lifecycle& l,Cooperation* c,na_handle h,const na_recovery_charge& q) {
    auto& p=*impl_;if(!p.ready)return NA_BUSY;if(q.struct_size!=sizeof(q)||q.reserved||!q.request_id||(!q.actions&&!q.model_requests&&!q.cost_micro_cny))return NA_INVALID_ARGUMENT;
    if(q.request_id<=p.saved.last_charge.request_id)return !std::memcmp(&q,&p.saved.last_charge,sizeof(q))?static_cast<na_status>(NA_OK):static_cast<na_status>(NA_CONFLICT);
    if(q.expected_generation!=p.saved.generation)return NA_CONFLICT;
    if(q.actions>p.saved.action_limit-p.saved.action_used||q.model_requests>p.saved.model_limit-p.saved.model_used||q.cost_micro_cny>p.saved.cost_limit-p.saved.cost_used)return NA_CAPACITY_EXCEEDED;
    State s=p.saved;s.action_used+=q.actions;s.model_used+=q.model_requests;s.cost_used+=q.cost_micro_cny;s.last_charge=q;auto rc=p.capture(l,c,h,p.weights,s);return rc?rc:p.persist(std::move(s));
}
na_status Recovery::prepare(Lifecycle& l,Cooperation* c,na_handle host,na_handle action,std::uint32_t op,std::uint64_t deadline,na_dispatch& out) {
    auto& p=*impl_;if(!p.ready)return NA_BUSY;if(p.health)return p.health;na_action_info info{};auto rc=l.action_get(action,info);if(rc)return rc;if(info.host!=host)return NA_INVALID_HANDLE;
    if(op==NA_ADAPTER_EXECUTE&&p.saved.action_used==p.saved.action_limit)return NA_CAPACITY_EXCEEDED;
    State s=p.saved;na_dispatch packet{};rc=l.action_prepare(action,op,deadline,packet);if(rc)return rc;if(op==NA_ADAPTER_EXECUTE)++s.action_used;
    try{rc=p.capture(l,c,host,p.weights,s);if(!rc)rc=p.persist(std::move(s));}catch(...){na_action_info ignored{};l.action_complete(packet.lease,nullptr,ignored);throw;}
    if(rc){na_action_info ignored{};l.action_complete(packet.lease,nullptr,ignored);return rc;}out=packet;return NA_OK;
}
na_status Recovery::complete(Lifecycle& l,Cooperation* c,na_handle host,na_handle lease,const na_command_reply* reply,na_action_info& out) {
    auto& p=*impl_;if(!p.ready)return NA_BUSY;if(p.health)return p.health;
    na_handle actual=0;auto valid=l.lease_host(lease,actual);if(valid)return valid;if(actual!=host)return NA_INVALID_HANDLE;
    auto rc=l.action_complete(lease,reply,out);if(out.action&&out.host!=host)return NA_INVALID_HANDLE;if(!out.action)return rc;
    State s=p.saved;auto saved=p.capture(l,c,host,p.weights,s);if(!saved)saved=p.persist(std::move(s));return saved?saved:rc;
}
na_status Recovery::checkpoint() {
    auto& p=*impl_;if(p.health)return p.health;if(!p.saved.generation)return NA_NOT_FOUND;const auto bytes=record(p.saved);const auto temp=p.directory/"recovery.tmp";
    {File f;if(!f.open(temp,true))return NA_IO_ERROR;f.seek(0);if(!f.truncate()||!f.write(bytes.data(),static_cast<std::uint32_t>(bytes.size()))||!f.flush())return NA_IO_ERROR;}
    if(!replace(temp,p.directory/"recovery.nac"))return NA_IO_ERROR;
    p.journal.seek(0);if(!p.journal.truncate()||!p.journal.flush()){p.health=NA_IO_ERROR;return p.health;}return NA_OK;
}
void Recovery::info(na_recovery_info& out){auto& p=*impl_;auto& s=p.saved;out={};out.struct_size=sizeof(out);out.restored=p.restored?1u:0u;out.agents=static_cast<std::uint32_t>(p.agents.size());out.actions=static_cast<std::uint32_t>(p.actions.size());out.generation=s.generation;out.action_used=s.action_used;out.model_requests_used=s.model_used;out.cost_used_micro_cny=s.cost_used;out.action_limit=s.action_limit;out.model_request_limit=s.model_limit;out.cost_limit_micro_cny=s.cost_limit;out.restore_count=s.restores;out.dropped_messages=s.dropped;out.released_claims=s.released;}
na_status Recovery::agent(std::uint32_t i,na_recovery_agent& out){if(i>=impl_->agents.size())return NA_NOT_FOUND;out=impl_->agents[i];return NA_OK;}
na_status Recovery::action(std::uint32_t i,na_handle& out){if(i>=impl_->actions.size())return NA_NOT_FOUND;out=impl_->actions[i];return NA_OK;}
}
