#include "memory_store.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/falloc.h>
#endif
#endif

namespace native_agent::storage {
namespace {
using Clock=std::chrono::steady_clock;
std::uint64_t ns(Clock::duration d) { return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()); }
constexpr std::uint32_t header_size=32, record_base=156, record_max=1180;
std::uint32_t crc(const std::uint8_t* p,std::size_t n) {
    std::uint32_t c=~0u;
    for(std::size_t i=0;i<n;++i) { c^=p[i]; for(int bit=0;bit<8;++bit) c=(c>>1)^(0xedb88320u & (0u-(c&1u))); }
    return ~c;
}
void u32(std::vector<std::uint8_t>& b,std::uint32_t v) { for(unsigned i=0;i<4;++i) b.push_back(static_cast<std::uint8_t>(v>>(i*8))); }
void u64(std::vector<std::uint8_t>& b,std::uint64_t v) { for(unsigned i=0;i<8;++i) b.push_back(static_cast<std::uint8_t>(v>>(i*8))); }
std::uint32_t r32(const std::uint8_t* p) { std::uint32_t v=0; for(unsigned i=0;i<4;++i) v|=std::uint32_t(p[i])<<(i*8); return v; }
std::uint64_t r64(const std::uint8_t* p) { std::uint64_t v=0; for(unsigned i=0;i<8;++i) v|=std::uint64_t(p[i])<<(i*8); return v; }
bool name_ok(const std::string& s) {
    if(s.empty() || s.size()>63) return false;
    for(unsigned char c:s) if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='.'||c=='-')) return false;
    return true;
}
struct Key {
    std::uint64_t host,instance,world,team,session,actor;
    std::uint32_t direction,scope;
    std::string name;
    auto fields() const { return std::tie(host,instance,world,direction,scope,team,session,actor,name); }
    bool operator<(const Key& b) const { return fields()<b.fields(); }
};
bool key_of(const Principal& p,Scope scope,const std::string& name,Key& k) {
    if(!p.host || !p.instance || !p.world || !p.session || !p.actor || !name_ok(name) ||
       p.permissions>15 || (p.direction!=1 && p.direction!=2 && p.direction!=4 && p.direction!=8)) return false;
    k={p.host,p.instance,p.world,0,0,0,p.direction|(p.permissions<<8),static_cast<std::uint32_t>(scope),name};
    if(scope==Scope::actor) { k.session=p.session; k.actor=p.actor; }
    else if(scope==Scope::session) k.session=p.session;
    else if(scope==Scope::team && p.team) k.team=p.team;
    else return false;
    return true;
}
struct Row { std::vector<std::uint8_t> bytes; std::uint64_t version=0,sequence=0; Tier tier=Tier::memory; };
struct Event { Key key; Row row; Clock::time_point admitted; };
std::vector<std::uint8_t> header(const char* magic,std::uint64_t watermark,std::uint64_t count) {
    std::vector<std::uint8_t> b(magic,magic+4); u32(b,2); u64(b,watermark); u64(b,count); u32(b,0); u32(b,crc(b.data(),b.size())); return b;
}
std::vector<std::uint8_t> encode(const Key& k,const Row& r) {
    std::vector<std::uint8_t> b{'N','A','E','1'}; b.reserve(record_max);
    u32(b,record_base+static_cast<std::uint32_t>(r.bytes.size())); u64(b,r.sequence);
    for(auto n:{k.host,k.instance,k.world,k.team,k.session,k.actor}) u64(b,n);
    u32(b,k.direction); u32(b,k.scope);
    const auto start=b.size(); b.resize(start+64,0); std::memcpy(b.data()+start,k.name.data(),k.name.size());
    u64(b,r.version); u32(b,static_cast<std::uint32_t>(r.tier)); u32(b,static_cast<std::uint32_t>(r.bytes.size()));
    b.insert(b.end(),r.bytes.begin(),r.bytes.end()); u32(b,crc(b.data(),b.size())); return b;
}
bool decode(const std::vector<std::uint8_t>& b,Key& k,Row& r) {
    if(b.size()<record_base || b.size()>record_max || std::memcmp(b.data(),"NAE1",4) || r32(b.data()+4)!=b.size() ||
       r32(b.data()+b.size()-4)!=crc(b.data(),b.size()-4)) return false;
    const auto* p=b.data();
    if(!std::memchr(p+72,0,64) || r32(p+148)>1024 || b.size()!=record_base+r32(p+148)) return false;
    k={r64(p+16),r64(p+24),r64(p+32),r64(p+40),r64(p+48),r64(p+56),r32(p+64),r32(p+68),reinterpret_cast<const char*>(p+72)};
    const auto direction=k.direction&15u;
    if(!k.host || !k.instance || !k.world || !name_ok(k.name) || (k.direction&~0xf0fu) || (direction!=1&&direction!=2&&direction!=4&&direction!=8)) return false;
    if((k.scope==1 && (!k.session||!k.actor||k.team)) || (k.scope==2 && (!k.session||k.actor||k.team)) ||
       (k.scope==3 && (!k.team||k.session||k.actor)) || k.scope<1 || k.scope>3) return false;
    r.version=r64(p+136); r.sequence=r64(p+8); r.tier=static_cast<Tier>(r32(p+144));
    if(!r.version || !r.sequence || (r.tier!=Tier::ordinary&&r.tier!=Tier::critical)) return false;
    r.bytes.assign(b.begin()+152,b.end()-4); return true;
}
class File {
public:
    File()=default;
    ~File() { close(); }
    void close() {
#ifdef _WIN32
        if(h_!=INVALID_HANDLE_VALUE) { CloseHandle(h_); h_=INVALID_HANDLE_VALUE; }
#else
        if(h_>=0) { ::close(h_); h_=-1; }
#endif
    }
    bool open(const std::filesystem::path& path,bool create,bool exclusive=false) {
#ifdef _WIN32
        h_=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,exclusive?FILE_SHARE_READ:0,nullptr,create?OPEN_ALWAYS:OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(h_==INVALID_HANDLE_VALUE) {
            const auto error=GetLastError();
            open_error_=(error==ERROR_SHARING_VIOLATION||error==ERROR_LOCK_VIOLATION)?Code::busy:Code::io_error;
        }
        return h_!=INVALID_HANDLE_VALUE;
#else
        h_=::open(path.c_str(),O_RDWR|(create?O_CREAT:0),0600);
        if(h_<0) { open_error_=Code::io_error; return false; }
        if(exclusive && flock(h_,LOCK_EX|LOCK_NB)) { open_error_=(errno==EWOULDBLOCK)?Code::busy:Code::io_error; close(); return false; }
        return true;
#endif
    }
    Code open_error() const noexcept { return open_error_; }
    bool read(std::uint8_t* data,std::size_t count) {
#ifdef _WIN32
        DWORD n=0; return ReadFile(h_,data,static_cast<DWORD>(count),&n,nullptr)&&n==count;
#else
        while(count) { auto n=::read(h_,data,count); if(n<=0) return false; data+=n; count-=static_cast<std::size_t>(n); } return true;
#endif
    }
    bool write(const std::vector<std::uint8_t>& b) {
#ifdef _WIN32
        DWORD n=0; return WriteFile(h_,b.data(),static_cast<DWORD>(b.size()),&n,nullptr)&&n==b.size();
#else
        const auto* p=b.data(); auto remaining=b.size();
        while(remaining) { auto n=::write(h_,p,remaining); if(n<=0) return false; p+=n; remaining-=static_cast<std::size_t>(n); } return true;
#endif
    }
    bool seek(std::uint64_t offset) {
#ifdef _WIN32
        LARGE_INTEGER n; n.QuadPart=static_cast<LONGLONG>(offset); return SetFilePointerEx(h_,n,nullptr,FILE_BEGIN)!=0;
#else
        return lseek(h_,static_cast<off_t>(offset),SEEK_SET)>=0;
#endif
    }
    bool truncate(std::uint64_t offset) {
        if(!seek(offset)) return false;
#ifdef _WIN32
        return SetEndOfFile(h_)!=0;
#else
        return ftruncate(h_,static_cast<off_t>(offset))==0;
#endif
    }
    bool reserve(std::uint64_t limit) {
#ifdef _WIN32
        FILE_ALLOCATION_INFO allocation{}; allocation.AllocationSize.QuadPart=static_cast<LONGLONG>(limit);
        return SetFileInformationByHandle(h_,FileAllocationInfo,&allocation,sizeof(allocation))!=0;
#elif defined(__linux__)
        return fallocate(h_,FALLOC_FL_KEEP_SIZE,0,static_cast<off_t>(limit))==0;
#else
        (void)limit; return false;
#endif
    }
    bool flush() {
#ifdef _WIN32
        return FlushFileBuffers(h_)!=0;
#else
        return fsync(h_)==0;
#endif
    }
    std::uint64_t size() {
#ifdef _WIN32
        LARGE_INTEGER n{}; if(!GetFileSizeEx(h_,&n)) throw StoreError(Code::io_error); return static_cast<std::uint64_t>(n.QuadPart);
#else
        struct stat n{}; if(fstat(h_,&n)) throw StoreError(Code::io_error); return static_cast<std::uint64_t>(n.st_size);
#endif
    }
private:
    Code open_error_=Code::io_error;
#ifdef _WIN32
    HANDLE h_=INVALID_HANDLE_VALUE;
#else
    int h_=-1;
#endif
};
bool replace_file(const std::filesystem::path& from,const std::filesystem::path& to) {
#ifdef _WIN32
    return MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
#else
    if(::rename(from.c_str(),to.c_str())) return false;
    auto fd=::open(to.parent_path().c_str(),O_RDONLY|O_DIRECTORY); if(fd<0) return false;
    const bool ok=fsync(fd)==0; ::close(fd); return ok;
#endif
}
}

struct MemoryStore::Impl {
    Config config;
    File journal;
    std::map<Key,Row> rows;
    std::deque<Event> queue;
    std::mutex mutex;
    std::condition_variable wake,changed;
    std::thread worker;
    Stats state;
    std::vector<std::uint64_t> samples;
    bool stopping=false,checkpoint_requested=false,checkpoint_active=false;
    std::uint64_t checkpoint_generation=0,checkpoint_done=0;
    Clock::time_point oldest{};

    bool fault(const char* stage) noexcept {
        try { return !config.fault || config.fault(stage); } catch(...) { return false; }
    }
    explicit Impl(Config c):config(std::move(c)) {
        if(config.directory.empty() || !config.max_entries || config.max_entries>16384 || !config.event_capacity || config.event_capacity>4096 ||
           !config.critical_capacity || config.critical_capacity>256 || !config.batch_max || config.batch_max>256 || !config.flush_ms ||
           config.flush_ms>25 || config.window_ms<config.flush_ms || config.window_ms>100 || config.journal_bytes_max<header_size+record_max ||
           config.checkpoint_bytes_max<header_size+record_max || config.journal_bytes_max>67108864 || config.checkpoint_bytes_max>33554432)
            throw StoreError(Code::invalid);
        std::error_code ec; std::filesystem::create_directories(config.directory,ec); if(ec) throw StoreError(Code::io_error);
        if(!journal.open(config.directory/"events.naj",true,true)) throw StoreError(journal.open_error());
        recover();
        if(!fault("reserve")||!journal.reserve(config.journal_bytes_max)) throw StoreError(Code::io_error);
        samples.reserve(65536); worker=std::thread([this] { run(); });
    }
    ~Impl() {
        { std::lock_guard<std::mutex> lock(mutex); stopping=true; wake.notify_all(); }
        if(worker.joinable()) worker.join();
    }
    void read_header(File& file,const char* magic,std::uint64_t& mark,std::uint64_t& count) {
        std::array<std::uint8_t,header_size> b{};
        if(!file.seek(0)||!file.read(b.data(),b.size())) throw StoreError(Code::corrupt);
        if(std::memcmp(b.data(),magic,4)) throw StoreError(Code::corrupt);
        if(r32(b.data()+4)!=2) throw StoreError(Code::incompatible);
        if(r32(b.data()+28)!=crc(b.data(),28) || r32(b.data()+24)) throw StoreError(Code::corrupt);
        mark=r64(b.data()+8); count=r64(b.data()+16);
    }
    bool read_record(File& file,std::uint64_t remaining,Key& key,Row& row,std::uint64_t& consumed) {
        consumed=0; if(remaining<8) return false;
        std::array<std::uint8_t,8> first{}; if(!file.read(first.data(),first.size())) throw StoreError(Code::io_error);
        if(std::memcmp(first.data(),"NAE1",4)) throw StoreError(Code::corrupt);
        const auto length=r32(first.data()+4);
        if(length<record_base || length>record_max) throw StoreError(Code::corrupt);
        if(remaining<length) return false;
        std::vector<std::uint8_t> b(first.begin(),first.end()); b.resize(length);
        if(!file.read(b.data()+8,length-8)) throw StoreError(Code::io_error);
        if(!decode(b,key,row)) throw StoreError(Code::corrupt);
        consumed=length; return true;
    }
    void recover() {
        const auto cp=config.directory/"memory.nac";
        if(std::filesystem::exists(cp)) {
            File checkpoint; if(!checkpoint.open(cp,false)) throw StoreError(Code::io_error);
            state.checkpoint_bytes=checkpoint.size();
            if(state.checkpoint_bytes>config.checkpoint_bytes_max) throw StoreError(Code::capacity);
            std::uint64_t count=0; read_header(checkpoint,"NAC1",state.durable_sequence,count);
            if(count>config.max_entries) throw StoreError(Code::capacity);
            std::uint64_t offset=header_size;
            for(std::uint64_t i=0;i<count;++i) {
                Key k{}; Row r; std::uint64_t consumed=0;
                if(!read_record(checkpoint,state.checkpoint_bytes-offset,k,r,consumed) || r.sequence>state.durable_sequence || rows.count(k)) throw StoreError(Code::corrupt);
                offset+=consumed; rows.emplace(std::move(k),std::move(r));
            }
            if(offset!=state.checkpoint_bytes) throw StoreError(Code::corrupt);
        }
        state.journal_bytes=journal.size();
        if(state.journal_bytes>config.journal_bytes_max) throw StoreError(Code::capacity);
        if(!state.journal_bytes) {
            if(!journal.write(header("NAJ1",state.durable_sequence,0))||!journal.flush()) throw StoreError(Code::io_error);
            state.journal_bytes=header_size;
        }
        // A crash during post-checkpoint truncation can leave a partial header.
        // A valid checkpoint is already durable at that boundary, so a short
        // journal may safely be regenerated from its watermark.
        if(state.journal_bytes<header_size) {
            if(!state.checkpoint_bytes) throw StoreError(Code::corrupt);
            if(!journal.truncate(0)||!journal.write(header("NAJ1",state.durable_sequence,0))||!journal.flush()) throw StoreError(Code::io_error);
            state.journal_bytes=header_size;
        }
        std::uint64_t base=0,count=0; read_header(journal,"NAJ1",base,count);
        if(count || base>state.durable_sequence) throw StoreError(Code::corrupt);
        auto previous=base,offset=std::uint64_t(header_size);
        while(offset<state.journal_bytes) {
            Key k{}; Row r; std::uint64_t consumed=0;
            if(!read_record(journal,state.journal_bytes-offset,k,r,consumed)) break;
            if(previous==std::numeric_limits<std::uint64_t>::max() || r.sequence!=previous+1) throw StoreError(Code::corrupt);
            previous=r.sequence; offset+=consumed;
            if(r.sequence<=state.durable_sequence) continue;
            auto it=rows.find(k);
            if(it==rows.end()) {
                if(rows.size()==config.max_entries) throw StoreError(Code::capacity);
                if(r.version!=1) throw StoreError(Code::corrupt);
            } else if(it->second.tier!=r.tier || it->second.version==std::numeric_limits<std::uint64_t>::max() || r.version!=it->second.version+1) throw StoreError(Code::corrupt);
            rows[std::move(k)]=std::move(r);
        }
        state.durable_sequence=std::max(state.durable_sequence,previous); state.last_sequence=state.durable_sequence;
        if(!journal.truncate(offset)||!journal.flush()) throw StoreError(Code::io_error);
        state.journal_bytes=offset; state.entries=rows.size();
    }
    void set_error(Code c) { if(state.health==Code::ok) state.health=c; changed.notify_all(); }
    void check_window() {
        if((state.ordinary_pending || state.critical_pending) && ns(Clock::now()-oldest)>std::uint64_t(config.window_ms)*1000000) set_error(Code::window_exceeded);
    }
    bool save_checkpoint() {
        std::vector<std::pair<Key,Row>> snapshot;
        std::uint64_t watermark=0;
        {
            std::lock_guard<std::mutex> lock(mutex); watermark=state.durable_sequence;
            for(const auto& row:rows) if(row.second.tier!=Tier::memory) snapshot.push_back(row);
        }
        std::uint64_t bytes=header_size;
        for(const auto& row:snapshot) bytes+=record_base+row.second.bytes.size();
        if(bytes>config.checkpoint_bytes_max) return false;
        const auto path=config.directory/"checkpoint.tmp";
        File file;
        if(!file.open(path,true)||!file.truncate(0)||!file.write(header("NAC1",watermark,snapshot.size()))) return false;
        for(const auto& row:snapshot) if(!file.write(encode(row.first,row.second))) return false;
        if(!fault("checkpoint_flush")||!file.flush()||!fault("checkpoint_flushed")) return false;
        file.close();
        if(!fault("checkpoint_replace")||!replace_file(path,config.directory/"memory.nac")||!fault("checkpoint_replaced")) return false;
        // Keep the old journal header and its original base: replacing that
        // header in place could tear and make an otherwise safe checkpoint
        // unrecoverable. Truncate to zero, then write a fresh short header.
        if(!journal.truncate(0)||!fault("journal_truncated")||!fault("reserve")||!journal.reserve(config.journal_bytes_max)||!journal.write(header("NAJ1",watermark,0))||!journal.flush()) return false;
        {
            std::lock_guard<std::mutex> lock(mutex); state.journal_bytes=header_size; state.checkpoint_bytes=bytes;
        }
        return true;
    }
    void run() noexcept {
        try {
            for(;;) {
                std::vector<Event> batch;
                bool cp=false;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait(lock,[&] { return stopping||!queue.empty()||checkpoint_requested; });
                    if(state.health!=Code::ok) { if(stopping) return; wake.wait(lock,[&] { return stopping; }); return; }
                    if(queue.empty()) {
                        if(checkpoint_requested) { checkpoint_active=true; cp=true; }
                        else if(stopping) return;
                    } else {
                        if(!stopping&&!checkpoint_requested&&!state.critical_pending&&queue.size()<config.batch_max)
                            wake.wait_until(lock,queue.front().admitted+std::chrono::milliseconds(config.flush_ms),[&] { return stopping||checkpoint_requested||state.critical_pending||queue.size()>=config.batch_max; });
                        check_window();
                        if(state.health!=Code::ok) continue;
                        const auto n=std::min<std::size_t>(queue.size(),config.batch_max); batch.reserve(n);
                        for(std::size_t i=0;i<n;++i) { batch.push_back(std::move(queue.front())); queue.pop_front(); }
                    }
                }
                if(cp) {
                    const bool ok=save_checkpoint();
                    std::lock_guard<std::mutex> lock(mutex);
                    checkpoint_done=checkpoint_generation; checkpoint_requested=false; checkpoint_active=false;
                    if(!ok) set_error(Code::io_error);
                    changed.notify_all(); continue;
                }
                if(batch.empty()) continue;
                bool ok=fault("write"); std::uint64_t bytes=0;
                for(const auto& event:batch) {
                    auto b=encode(event.key,event.row); bytes+=b.size();
                    if(ok) ok=journal.write(b);
                }
                if(ok) ok=fault("flush")&&journal.flush()&&fault("flushed");
                const auto completed=Clock::now();
                std::lock_guard<std::mutex> lock(mutex);
                if(!ok) { set_error(Code::io_error); continue; }
                state.journal_bytes+=bytes; ++state.flushes;
                for(const auto& event:batch) {
                    const auto latency=ns(completed-event.admitted);
                    state.max_persist_ns=std::max(state.max_persist_ns,latency);
                    if(samples.size()<65536) samples.push_back(latency);
                    if(event.row.tier==Tier::ordinary) --state.ordinary_pending; else --state.critical_pending;
                }
                state.durable_sequence=batch.back().row.sequence;
                if(!queue.empty()) oldest=queue.front().admitted;
                if(state.max_persist_ns>std::uint64_t(config.window_ms)*1000000) set_error(Code::window_exceeded);
                changed.notify_all();
            }
        } catch(...) { std::lock_guard<std::mutex> lock(mutex); set_error(Code::io_error); }
    }
};
MemoryStore::MemoryStore(Config c):impl_(std::make_unique<Impl>(std::move(c))) {}
MemoryStore::~MemoryStore()=default;
WriteResult MemoryStore::put(const Principal& principal,Scope scope,const std::string& name,const std::vector<std::uint8_t>& bytes,std::uint64_t expected,Tier tier) {
    Key key{};
    if(!key_of(principal,scope,name,key)||bytes.size()>1024||(tier!=Tier::memory&&tier!=Tier::ordinary&&tier!=Tier::critical)) return {Code::invalid};
    auto& p=*impl_; const auto started=Clock::now(); std::unique_lock<std::mutex> lock(p.mutex);
    WriteResult out; out.lock_wait_ns=ns(Clock::now()-started);
    const auto reject=[&](Code c) { ++p.state.rejected; out.code=c; return out; };
    auto it=p.rows.find(key);
    const auto current=it==p.rows.end()?0:it->second.version;
    if(current!=expected || (it!=p.rows.end() && it->second.tier!=tier)) return reject(Code::conflict);
    if(current==std::numeric_limits<std::uint64_t>::max() || (it==p.rows.end()&&p.rows.size()==p.config.max_entries)) return reject(Code::capacity);
    if(tier!=Tier::memory) {
        p.check_window();
        if(p.state.health!=Code::ok) return reject(p.state.health);
        if(p.checkpoint_requested||p.checkpoint_active) return reject(Code::busy);
        if((tier==Tier::ordinary&&p.state.ordinary_pending==p.config.event_capacity)||(tier==Tier::critical&&p.state.critical_pending==p.config.critical_capacity)) return reject(Code::backpressure);
        // Include queued and in-flight records in the disk-capacity reservation.
        const auto reserved=(p.state.last_sequence-p.state.durable_sequence)*record_max;
        if(p.state.last_sequence==std::numeric_limits<std::uint64_t>::max() || p.state.journal_bytes+reserved+record_max>p.config.journal_bytes_max) return reject(Code::capacity);
    }
    Row row{bytes,current+1,tier==Tier::memory?0:p.state.last_sequence+1,tier};
    // Allocate all fallible memory before publishing the state or sequence.
    if(tier!=Tier::memory) p.queue.push_back(Event{key,row,Clock::now()});
    try { p.rows.insert_or_assign(key,row); } catch(...) { if(tier!=Tier::memory) p.queue.pop_back(); throw; }
    out.version=row.version; out.sequence=row.sequence; ++p.state.accepted; p.state.entries=p.rows.size();
    if(tier==Tier::memory) return out;
    if(!p.state.ordinary_pending&&!p.state.critical_pending) p.oldest=p.queue.back().admitted;
    p.state.last_sequence=row.sequence;
    if(tier==Tier::ordinary) ++p.state.ordinary_pending; else ++p.state.critical_pending;
    p.state.ordinary_peak=std::max(p.state.ordinary_peak,p.state.ordinary_pending); p.state.critical_peak=std::max(p.state.critical_peak,p.state.critical_pending);
    p.wake.notify_one();
    if(tier==Tier::critical) {
        if(!p.changed.wait_until(lock,started+std::chrono::milliseconds(p.config.window_ms),[&] { return p.state.durable_sequence>=row.sequence||p.state.health!=Code::ok; })) p.set_error(Code::window_exceeded);
        if(p.state.durable_sequence<row.sequence) out.code=p.state.health;
    }
    return out;
}
Code MemoryStore::get(const Principal& principal,Scope scope,const std::string& name,Value& out) {
    out={}; Key key{}; if(!key_of(principal,scope,name,key)) return Code::invalid;
    auto& p=*impl_; std::lock_guard<std::mutex> lock(p.mutex);
    const auto it=p.rows.find(key); if(it==p.rows.end()) return Code::not_found;
    const auto& row=it->second; out={row.bytes,row.version,row.sequence,row.tier,row.sequence!=0&&row.sequence<=p.state.durable_sequence}; return Code::ok;
}
Code MemoryStore::barrier() {
    auto& p=*impl_; std::unique_lock<std::mutex> lock(p.mutex); const auto sequence=p.state.last_sequence;
    p.wake.notify_one();
    if(!p.changed.wait_for(lock,std::chrono::milliseconds(p.config.window_ms),[&] { return p.state.durable_sequence>=sequence||p.state.health!=Code::ok; })) p.set_error(Code::window_exceeded);
    return p.state.health;
}
Code MemoryStore::checkpoint() {
    auto& p=*impl_; std::unique_lock<std::mutex> lock(p.mutex);
    if(p.state.health!=Code::ok) return p.state.health;
    if(p.checkpoint_requested||p.checkpoint_active) return Code::busy;
    p.checkpoint_requested=true; const auto generation=++p.checkpoint_generation; p.wake.notify_one();
    p.changed.wait(lock,[&] { return p.checkpoint_done>=generation||p.state.health!=Code::ok; }); return p.state.health;
}
Stats MemoryStore::stats() {
    auto& p=*impl_; std::lock_guard<std::mutex> lock(p.mutex); p.check_window(); auto s=p.state;
    if(s.ordinary_pending||s.critical_pending) s.oldest_pending_ns=ns(Clock::now()-p.oldest);
    return s;
}
std::vector<std::uint64_t> MemoryStore::drain_persistence_samples() {
    auto& p=*impl_; std::lock_guard<std::mutex> lock(p.mutex); std::vector<std::uint64_t> out; out.swap(p.samples); p.samples.reserve(65536); return out;
}
}
