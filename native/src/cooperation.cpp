#include "cooperation.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <vector>
namespace native_agent::detail {
namespace {
struct Domain {
    na_handle host=0;
    std::uint64_t world=0,team=0;
    std::uint32_t direction=0,permissions=0;
    bool operator==(const Domain& b) const { return host==b.host&&world==b.world&&team==b.team&&direction==b.direction&&permissions==b.permissions; }
};
na_status context(Lifecycle& life,na_handle a,Domain& d,na_agent_info& info) {
    auto rc=life.memory_context(a,info,d.direction,d.team); if(rc) return rc;
    if(!(info.permissions&NA_TEAM)||!d.team) return NA_PERMISSION_DENIED;
    d.host=info.host; d.world=info.identity.world_generation; d.permissions=info.permissions; return NA_OK;
}
bool kind(std::uint32_t k) { return k==NA_COOP_TASK||k==NA_COOP_RESOURCE; }
bool live(Lifecycle& life,na_handle a,const Domain& d) {
    na_agent_info info{}; Domain actual; return !context(life,a,actual,info)&&actual==d;
}
bool same(const na_coop_claim_request& a,const na_coop_claim_request& b) { return a.kind==b.kind&&a.key==b.key&&a.request_id==b.request_id&&a.expected_version==b.expected_version&&a.ttl_ns==b.ttl_ns; }
bool same(const na_coop_message_request& a,const na_coop_message_request& b) { return a.channel==b.channel&&a.message_id==b.message_id&&a.target==b.target&&a.ttl_ns==b.ttl_ns&&a.data_size==b.data_size&&!std::memcmp(a.data,b.data,a.data_size); }
}
struct Cooperation::Impl {
    struct Message { Domain domain; na_coop_message value{}; };
    struct Claim { Domain domain; na_coop_claim_view value{}; };
    struct Member { na_handle agent=0; Domain domain; na_coop_claim_request last_claim{}; std::uint64_t claim_version=0; na_coop_message_request last_message{}; na_coop_message sent{}; };
    struct Endpoint {
        na_handle host=0; std::uint64_t world=0; na_coop_config config{};
        std::vector<Message> messages; std::vector<Claim> claims; std::vector<Member> members;
        std::size_t bytes() const { return messages.capacity()*sizeof(Message)+claims.capacity()*sizeof(Claim)+members.capacity()*sizeof(Member); }
    };
    std::array<Endpoint,NA_MAX_HOSTS> endpoints;
    std::uint64_t sequence=0,version=0;
    std::uint64_t next_version() { if(version==UINT64_MAX) throw Error(ErrorCode::capacity_exceeded,"cooperation version exhausted"); return ++version; }
    void sweep(Lifecycle& life) {
        const auto now=monotonic_time_ns();
        for(auto& e:endpoints) if(e.host) {
            na_host_info h{};
            if(life.host_info(e.host,h)||!h.connected) { e=Endpoint{}; continue; }
            if(h.world_generation!=e.world) { e.messages.clear();e.claims.clear();e.members.clear();e.world=h.world_generation; }
            e.messages.erase(std::remove_if(e.messages.begin(),e.messages.end(),[&](const auto& m){ return m.value.expires_monotonic_ns<=now||!live(life,m.value.sender,m.domain)||(m.value.target&&!live(life,m.value.target,m.domain)); }),e.messages.end());
            for(auto& c:e.claims) if(c.value.owner&&(c.value.expires_monotonic_ns<=now||!live(life,c.value.owner,c.domain))) {
                c.value.owner=0;c.value.state=NA_COOP_AVAILABLE;c.value.expires_monotonic_ns=0;c.value.version=next_version();
            }
            e.members.erase(std::remove_if(e.members.begin(),e.members.end(),[&](const auto& m){return !live(life,m.agent,m.domain);}),e.members.end());
        }
    }
    na_status access(Lifecycle& life,na_handle agent,Endpoint*& e,Domain& d,na_agent_info& info,bool mutation=true) {
        auto rc=context(life,agent,d,info);if(rc)return rc;
        sweep(life);
        for(auto& endpoint:endpoints) if(endpoint.host==d.host) { e=&endpoint;return mutation&&info.paused?NA_PAUSED:NA_OK; }
        return NA_INVALID_HANDLE;
    }
    static Member* member(Endpoint& e,na_handle a,const Domain& d) {
        for(auto& m:e.members) if(m.agent==a) return &m;
        if(e.members.size()==e.config.max_members) return nullptr;
        e.members.push_back({});auto& m=e.members.back();m.agent=a;m.domain=d;return &m;
    }
    static Claim* find(Endpoint& e,const Domain& d,std::uint32_t k,std::uint64_t key) {
        for(auto& c:e.claims) if(c.domain==d&&c.value.kind==k&&c.value.key==key) return &c;
        return nullptr;
    }
    static bool ttl(const Endpoint& e,std::uint64_t t) { return t&&t<=e.config.max_ttl_ns&&t<=UINT64_MAX-monotonic_time_ns(); }
};
Cooperation::Cooperation():impl_(std::make_unique<Impl>()) {}
Cooperation::~Cooperation()=default;
std::size_t Cooperation::storage_bytes() const noexcept { std::size_t n=sizeof(Impl);for(const auto& e:impl_->endpoints)n+=e.bytes();return n; }
na_status Cooperation::open(Lifecycle& life,na_handle host,const na_coop_config& c) {
    if(c.struct_size<sizeof(c)||!c.max_messages||c.max_messages>NA_COOP_MAX_SLOTS||!c.max_claims||c.max_claims>NA_COOP_MAX_SLOTS||!c.max_members||c.max_members>NA_COOP_MAX_SLOTS||!c.max_ttl_ns||c.max_ttl_ns>60000000000ULL) return NA_INVALID_ARGUMENT;
    na_host_info h{};auto rc=life.host_info(host,h);if(rc)return rc;if(!h.owner_thread)return NA_WRONG_THREAD;if(!h.connected)return NA_DISCONNECTED;
    impl_->sweep(life);
    for(auto& e:impl_->endpoints)if(e.host==host)return NA_CONFLICT;
    for(auto& e:impl_->endpoints)if(!e.host) {
        Impl::Endpoint candidate;candidate.host=host;candidate.world=h.world_generation;candidate.config=c;
        candidate.messages.reserve(c.max_messages);candidate.claims.reserve(c.max_claims);candidate.members.reserve(c.max_members);e=std::move(candidate);return NA_OK;
    }
    return NA_CAPACITY_EXCEEDED;
}
na_status Cooperation::close(Lifecycle& life,na_handle host) {
    na_host_info h{};auto rc=life.host_info(host,h);if(rc)return rc;if(!h.owner_thread)return NA_WRONG_THREAD;
    for(auto& e:impl_->endpoints)if(e.host==host){e=Impl::Endpoint{};return NA_OK;}
    return NA_INVALID_HANDLE;
}
na_status Cooperation::send(Lifecycle& life,na_handle a,const na_coop_message_request& q,na_coop_message& out) {
    if(q.struct_size<sizeof(q)||q.reserved||!q.message_id||!q.channel||!q.data_size||q.data_size>NA_COOP_DATA_BYTES)return NA_INVALID_ARGUMENT;
    Impl::Endpoint* e=nullptr;Domain d;na_agent_info info{};auto rc=impl_->access(life,a,e,d,info);if(rc)return rc;
    if(!Impl::ttl(*e,q.ttl_ns))return NA_INVALID_ARGUMENT;
    if(q.target&&!live(life,q.target,d))return NA_PERMISSION_DENIED;
    auto* m=Impl::member(*e,a,d);if(!m)return NA_CAPACITY_EXCEEDED;
    if(q.message_id<=m->last_message.message_id) {
        if(!same(q,m->last_message))return NA_CONFLICT;
        if(m->sent.expires_monotonic_ns<=monotonic_time_ns())return NA_DEADLINE_EXCEEDED;
        out=m->sent;return NA_OK;
    }
    if(e->messages.size()==e->config.max_messages)return NA_BACKPRESSURE;
    if(impl_->sequence==UINT64_MAX)return NA_CAPACITY_EXCEEDED;
    na_coop_message value{};value.struct_size=sizeof(value);value.channel=q.channel;value.data_size=q.data_size;value.sequence=++impl_->sequence;value.message_id=q.message_id;value.sender=a;value.target=q.target;value.expires_monotonic_ns=monotonic_time_ns()+q.ttl_ns;std::copy_n(q.data,q.data_size,value.data);
    e->messages.push_back({d,value});m->last_message=q;m->sent=value;out=value;return NA_OK;
}
na_status Cooperation::receive(Lifecycle& life,na_handle a,const na_coop_receive_query& q,na_coop_message& out) {
    if(q.struct_size<sizeof(q)||!q.channel)return NA_INVALID_ARGUMENT;
    Impl::Endpoint* e=nullptr;Domain d;na_agent_info info{};auto rc=impl_->access(life,a,e,d,info,false);if(rc)return rc;
    if(q.after_sequence>impl_->sequence)return NA_INVALID_ARGUMENT;
    for(const auto& m:e->messages)if(m.domain==d&&m.value.channel==q.channel&&m.value.sequence>q.after_sequence&&(!m.value.target||m.value.target==a)) {out=m.value;return NA_OK;}
    out.sequence=impl_->sequence;return NA_NOT_FOUND;
}
na_status Cooperation::claim(Lifecycle& life,na_handle a,const na_coop_claim_request& q,na_coop_claim_view& out) {
    if(q.struct_size<sizeof(q)||!kind(q.kind)||!q.key||!q.request_id)return NA_INVALID_ARGUMENT;
    Impl::Endpoint* e=nullptr;Domain d;na_agent_info info{};auto rc=impl_->access(life,a,e,d,info);if(rc)return rc;if(!Impl::ttl(*e,q.ttl_ns))return NA_INVALID_ARGUMENT;
    auto* m=Impl::member(*e,a,d);if(!m)return NA_CAPACITY_EXCEEDED;
    auto* c=Impl::find(*e,d,q.kind,q.key);
    if(q.request_id<=m->last_claim.request_id) {
        if(!same(q,m->last_claim))return NA_CONFLICT;
        if(!c||c->value.version!=m->claim_version||c->value.owner!=a)return NA_CONFLICT;
        out=c->value;return NA_OK;
    }
    if(c) {
        out=c->value;
        if(c->value.version!=q.expected_version||c->value.state==NA_COOP_DONE||(c->value.owner&&c->value.owner!=a))return NA_CONFLICT;
    } else {
        if(q.expected_version)return NA_CONFLICT;
        if(e->claims.size()==e->config.max_claims)return NA_CAPACITY_EXCEEDED;
        e->claims.push_back({});c=&e->claims.back();c->domain=d;c->value.struct_size=sizeof(out);c->value.kind=q.kind;c->value.key=q.key;
    }
    c->value.version=impl_->next_version();c->value.owner=a;c->value.state=NA_COOP_HELD;c->value.expires_monotonic_ns=monotonic_time_ns()+q.ttl_ns;
    m->last_claim=q;m->claim_version=c->value.version;out=c->value;return NA_OK;
}
na_status Cooperation::inspect(Lifecycle& life,na_handle a,const na_coop_claim_query& q,na_coop_claim_view& out) {
    if(q.struct_size<sizeof(q)||!kind(q.kind)||!q.key)return NA_INVALID_ARGUMENT;
    Impl::Endpoint* e=nullptr;Domain d;na_agent_info info{};auto rc=impl_->access(life,a,e,d,info,false);if(rc)return rc;
    auto* c=Impl::find(*e,d,q.kind,q.key);if(!c)return NA_NOT_FOUND;out=c->value;return NA_OK;
}
na_status Cooperation::update(Lifecycle& life,na_handle a,const na_coop_change& q,na_coop_claim_view& out) {
    if(q.struct_size<sizeof(q)||!kind(q.kind)||!q.key||q.reserved||q.operation<NA_COOP_RELEASE||q.operation>NA_COOP_COMPLETE||(q.kind==NA_COOP_RESOURCE&&q.operation==NA_COOP_COMPLETE))return NA_INVALID_ARGUMENT;
    Impl::Endpoint* e=nullptr;Domain d;na_agent_info info{};auto rc=impl_->access(life,a,e,d,info);if(rc)return rc;
    auto* c=Impl::find(*e,d,q.kind,q.key);if(!c)return NA_NOT_FOUND;out=c->value;
    if(c->value.owner!=a)return NA_PERMISSION_DENIED;
    if(c->value.version!=q.expected_version)return NA_CONFLICT;
    c->value.version=impl_->next_version();c->value.owner=0;c->value.expires_monotonic_ns=0;c->value.state=q.operation==NA_COOP_COMPLETE?NA_COOP_DONE:NA_COOP_AVAILABLE;out=c->value;return NA_OK;
}
na_status Cooperation::resolve(Lifecycle& life,na_handle a,const na_coop_resolution& q,na_coop_claim_view& out) {
    if(q.struct_size<sizeof(q)||!kind(q.kind)||!q.key||(!q.target&&q.ttl_ns))return NA_INVALID_ARGUMENT;
    Impl::Endpoint* e=nullptr;Domain d;na_agent_info info{};auto rc=impl_->access(life,a,e,d,info);if(rc)return rc;
    if(!(info.permissions&NA_ENV_ADMIN))return NA_PERMISSION_DENIED;
    if(!info.owner_thread)return NA_WRONG_THREAD;
    if(q.target&&(!Impl::ttl(*e,q.ttl_ns)||!live(life,q.target,d)))return NA_PERMISSION_DENIED;
    auto* c=Impl::find(*e,d,q.kind,q.key);if(!c)return NA_NOT_FOUND;out=c->value;if(c->value.version!=q.expected_version)return NA_CONFLICT;
    c->value.version=impl_->next_version();c->value.owner=q.target;c->value.expires_monotonic_ns=q.target?monotonic_time_ns()+q.ttl_ns:0;c->value.state=q.target?NA_COOP_HELD:NA_COOP_AVAILABLE;out=c->value;return NA_OK;
}
na_status Cooperation::stats(Lifecycle& life,na_handle a,na_coop_stats& out) {
    Impl::Endpoint* e=nullptr;Domain d;na_agent_info info{};auto rc=impl_->access(life,a,e,d,info,false);if(rc)return rc;
    out={};out.struct_size=sizeof(out);out.latest_sequence=impl_->sequence;out.reserved_bytes=e->bytes();
    for(const auto& m:e->messages)if(m.domain==d)++out.messages;
    for(const auto& c:e->claims)if(c.domain==d){++out.claims;if(c.value.owner)++out.held;}
    return NA_OK;
}
na_status Cooperation::save(Lifecycle& life,na_handle host,snapshot::Bytes& bytes) {
    impl_->sweep(life);bytes.clear();
    for(auto& e:impl_->endpoints)if(e.host==host){snapshot::Writer w;w.pod(e.config);w.pod(impl_->sequence);w.pod(impl_->version);w.pod(static_cast<std::uint32_t>(e.messages.size()));w.pod(static_cast<std::uint32_t>(e.claims.size()));
        for(auto& c:e.claims){w.pod(c.domain.world);w.pod(c.domain.team);w.pod(c.domain.direction);w.pod(c.domain.permissions);w.pod(c.value);}bytes=std::move(w.bytes);return NA_OK;}
    return NA_OK;
}
na_status Cooperation::restore(Lifecycle& life,na_handle host,const snapshot::Bytes& bytes,std::uint32_t& dropped,std::uint32_t& released) {
    dropped=0;released=0;if(bytes.empty())return NA_OK;
    snapshot::Reader r{bytes};auto config=r.pod<na_coop_config>();auto sequence=r.pod<std::uint64_t>();auto version=r.pod<std::uint64_t>();auto messages=r.pod<std::uint32_t>();auto n=r.pod<std::uint32_t>();
    if(n>NA_COOP_MAX_SLOTS||n>config.max_claims||messages>config.max_messages||version==UINT64_MAX)return NA_CORRUPT_DATA;
    std::vector<Impl::Claim> claims;claims.reserve(n);
    for(unsigned i=0;i<n;++i){Impl::Claim c;c.domain.host=host;c.domain.world=r.pod<std::uint64_t>();c.domain.team=r.pod<std::uint64_t>();c.domain.direction=r.pod<std::uint32_t>();c.domain.permissions=r.pod<std::uint32_t>();c.value=r.pod<na_coop_claim_view>();
        if(c.value.struct_size!=sizeof(c.value)||!kind(c.value.kind)||!c.value.key||!c.value.version||c.value.version>version||c.value.state>NA_COOP_DONE)return NA_CORRUPT_DATA;
        if(c.value.owner){++released;c.value.owner=0;c.value.expires_monotonic_ns=0;c.value.state=NA_COOP_AVAILABLE;c.value.version=version+1;}claims.push_back(c);}
    r.end();auto rc=open(life,host,config);if(rc)return rc;
    for(auto& e:impl_->endpoints)if(e.host==host){e.claims=std::move(claims);break;}
    dropped=messages;impl_->sequence=std::max(impl_->sequence,sequence);impl_->version=std::max(impl_->version,version+1);return NA_OK;
}
}
