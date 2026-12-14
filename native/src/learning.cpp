#include "learning_internal.hpp"
#include "learning_snapshot.hpp"
#ifdef NA_WITH_LEARNING
#include "handles.hpp"
#include <array>
#include <memory>
#include <mutex>
#include <limits>
namespace {
using namespace native_agent;
struct Lease { na_handle id=0;std::uint64_t generation=0;std::shared_ptr<const na_weight_package> package; };
struct Context {
    std::mutex mutex;bool closed=false;na_weights_config config{};
    std::array<std::shared_ptr<const na_weight_package>,16> packages{};
    std::array<Lease,32> leases{};
    std::shared_ptr<const na_weight_package> active,previous;std::uint64_t generation=0;
};
struct Entry { na_handle id=0;std::shared_ptr<Context> context; };
std::array<Entry,8> registry;std::mutex registry_mutex;
std::shared_ptr<Context> find(na_handle h){std::lock_guard<std::mutex> l(registry_mutex);for(auto& e:registry)if(e.id==h&&h)return e.context;return {};}
template<class F>na_status safe(F f)noexcept{try{return f();}catch(const std::bad_alloc&){return NA_CAPACITY_EXCEEDED;}catch(...){return NA_INTERNAL_ERROR;}}
template<class F>na_status with(na_handle h,F f)noexcept{return safe([&]()->na_status{auto c=find(h);if(!c)return NA_INVALID_HANDLE;std::lock_guard<std::mutex> l(c->mutex);return c->closed?static_cast<na_status>(NA_INVALID_HANDLE):f(*c);});}
template<class T>bool output(T* p){if(!p||p->struct_size<sizeof(*p))return false;*p={};p->struct_size=sizeof(*p);return true;}
void info(Context& c,na_weights_info& o){o={};o.struct_size=sizeof(o);for(auto& p:c.packages)o.versions+=p?1u:0u;for(auto& l:c.leases)o.leases+=l.id?1u:0u;o.generation=c.generation;o.active_version=c.active?c.active->version:0;o.previous_version=c.previous?c.previous->version:0;}
std::shared_ptr<const na_weight_package> version(Context& c,std::uint64_t v){for(auto& p:c.packages)if(p&&p->version==v)return p;return {};}
}
namespace native_agent::learning {
na_status save_weights(na_handle h,snapshot::Bytes& bytes) {
    if(!h){bytes.clear();return NA_OK;}
    return with(h,[&](Context& c)->na_status{snapshot::Writer w;w.pod(c.config);w.pod(c.generation);w.pod(c.active?c.active->version:0ULL);w.pod(c.previous?c.previous->version:0ULL);unsigned count=0;for(auto& p:c.packages)if(p)++count;w.pod(count);for(auto& p:c.packages)if(p)w.pod(*p);bytes=std::move(w.bytes);return NA_OK;});
}
na_status restore_weights(const snapshot::Bytes& bytes,na_handle& h) {
    h=0;if(bytes.empty())return NA_OK;
    snapshot::Reader r{bytes};auto cfg=r.pod<na_weights_config>();auto gen=r.pod<std::uint64_t>();auto active=r.pod<std::uint64_t>();auto previous=r.pod<std::uint64_t>();auto n=r.pod<unsigned>();if(n>16||n>cfg.max_versions)return NA_CORRUPT_DATA;
    std::array<na_weight_package,16> packages{};for(unsigned i=0;i<n;++i)packages[i]=r.pod<na_weight_package>();r.end();
    auto rc=na_weights_open(&cfg,&h);if(rc)return rc;
    try {rc=with(h,[&](Context& c)->na_status{
        for(unsigned i=0;i<n;++i){const auto& p=packages[i];auto code=package(p);if(code)return code;if(p.feature_count!=cfg.evaluation.feature_count||p.dataset_id==cfg.evaluation.dataset_id||version(c,p.version))return NA_CORRUPT_DATA;
            auto parent=version(c,p.parent_version);if((i==0&&p.parent_version)||(i!=0&&!parent))return NA_CORRUPT_DATA;const auto error=mse(p,cfg.evaluation);if(!std::isfinite(error)||error>cfg.max_mse||(parent&&mse(*parent,cfg.evaluation)-error<cfg.min_improvement))return NA_PERMISSION_DENIED;
            c.packages[i]=std::make_shared<const na_weight_package>(p);}
        c.active=version(c,active);c.previous=version(c,previous);if((active&&!c.active)||(previous&&!c.previous)||(!gen&&active)||(gen&&!active))return NA_CORRUPT_DATA;c.generation=gen;return NA_OK;});
    }catch(...){na_weights_close(h);h=0;throw;}
    if(rc){na_weights_close(h);h=0;}return rc;
}
}
extern "C" {
na_status NA_CALL na_weights_seal(na_weight_package* p)noexcept{if(!p)return NA_INVALID_ARGUMENT;auto rc=native_agent::learning::package(*p,false);if(rc)return rc;p->checksum=native_agent::learning::checksum(*p);return NA_OK;}
na_status NA_CALL na_weights_open(const na_weights_config* q,na_handle* out)noexcept{
    if(!out)return NA_INVALID_ARGUMENT;
    *out=0;if(!q||q->struct_size!=sizeof(*q)||q->reserved||!q->max_versions||q->max_versions>16||!q->max_leases||q->max_leases>32||!learning::finite(q->max_mse)||q->max_mse<0||!learning::finite(q->min_improvement)||q->min_improvement<0)return NA_INVALID_ARGUMENT;
    auto rc=learning::dataset(q->evaluation);if(rc)return rc;
    return safe([&]()->na_status{std::lock_guard<std::mutex> l(registry_mutex);for(auto& e:registry)if(!e.id){auto c=std::make_shared<Context>();c->config=*q;e.id=detail::new_handle(detail::HandleKind::weights);e.context=std::move(c);*out=e.id;return NA_OK;}return NA_CAPACITY_EXCEEDED;});
}
na_status NA_CALL na_weights_register(na_handle h,const na_weight_package* p,na_weight_report* out)noexcept{
    if(!output(out)||!p)return NA_INVALID_ARGUMENT;
    return with(h,[&](Context& c)->na_status{
        auto rc=learning::package(*p);if(rc)return rc;
        if(p->feature_count!=c.config.evaluation.feature_count||p->dataset_id==c.config.evaluation.dataset_id)return NA_INVALID_ARGUMENT;
        if(version(c,p->version))return NA_CONFLICT;
        auto parent=version(c,p->parent_version);
        if(p->parent_version&&(!parent||!c.active||c.active->version!=p->parent_version))return NA_CONFLICT;
        if(!p->parent_version&&version(c,1)!=nullptr)return NA_CONFLICT;
        unsigned count=0;for(auto& v:c.packages)count+=v?1u:0u;
        if(!p->parent_version&&count)return NA_CONFLICT;
        if(count>=c.config.max_versions)return NA_CAPACITY_EXCEEDED;
        out->version=p->version;out->parent_version=p->parent_version;out->evaluation_dataset_id=c.config.evaluation.dataset_id;out->sample_count=c.config.evaluation.sample_count;
        out->mse=learning::mse(*p,c.config.evaluation);out->parent_mse=parent?learning::mse(*parent,c.config.evaluation):out->mse;
        if(!std::isfinite(out->mse)||out->mse>c.config.max_mse||(parent&&out->parent_mse-out->mse<c.config.min_improvement))return NA_PERMISSION_DENIED;
        for(auto& v:c.packages)if(!v){v=std::make_shared<const na_weight_package>(*p);out->accepted=1;return NA_OK;}
        return NA_CAPACITY_EXCEEDED;
    });
}
na_status NA_CALL na_weights_activate(na_handle h,std::uint64_t v,std::uint64_t expected,na_weights_info* out)noexcept{
    if(!output(out))return NA_INVALID_ARGUMENT;
    return with(h,[&](Context& c)->na_status{if(c.generation!=expected)return NA_CONFLICT;auto p=version(c,v);if(!p)return NA_NOT_FOUND;if(p!=c.active){if(c.generation==UINT64_MAX)return NA_CAPACITY_EXCEEDED;c.previous=c.active;c.active=p;++c.generation;}info(c,*out);return NA_OK;});
}
na_status NA_CALL na_weights_rollback(na_handle h,std::uint64_t expected,na_weights_info* out)noexcept{
    if(!output(out))return NA_INVALID_ARGUMENT;
    return with(h,[&](Context& c)->na_status{if(c.generation!=expected)return NA_CONFLICT;if(!c.previous)return NA_NOT_FOUND;if(c.generation==UINT64_MAX)return NA_CAPACITY_EXCEEDED;c.active.swap(c.previous);++c.generation;info(c,*out);return NA_OK;});
}
na_status NA_CALL na_weights_acquire(na_handle h,na_handle* out)noexcept{
    if(!out)return NA_INVALID_ARGUMENT;
    *out=0;return with(h,[&](Context& c)->na_status{if(!c.active)return NA_NOT_FOUND;for(unsigned i=0;i<c.config.max_leases;++i){auto& l=c.leases[i];if(!l.id){l.id=detail::new_handle(detail::HandleKind::weight_lease);l.generation=c.generation;l.package=c.active;*out=l.id;return NA_OK;}}return NA_BACKPRESSURE;});
}
na_status NA_CALL na_weights_predict(na_handle h,na_handle lease,const na_weight_input* q,na_weight_output* out)noexcept{
    if(!output(out)||!q||q->struct_size!=sizeof(*q)||!q->feature_count||q->feature_count>8)return NA_INVALID_ARGUMENT;
    for(unsigned i=0;i<8;++i)if(!learning::finite(q->features[i])||(i>=q->feature_count&&q->features[i]!=0))return NA_INVALID_ARGUMENT;
    // Copy the immutable package pin, then calculate outside the registry lock.
    std::shared_ptr<const na_weight_package> p;std::uint64_t generation=0;
    auto rc=with(h,[&](Context& c)->na_status{for(auto& l:c.leases)if(l.id==lease&&lease){if(q->feature_count!=l.package->feature_count)return NA_INVALID_ARGUMENT;p=l.package;generation=l.generation;return NA_OK;}return NA_INVALID_HANDLE;});if(rc)return rc;
    out->value=learning::predict(*p,q->features);out->version=p->version;out->generation=generation;return NA_OK;
}
na_status NA_CALL na_weights_release(na_handle h,na_handle lease)noexcept{return with(h,[&](Context& c)->na_status{for(auto& l:c.leases)if(l.id==lease&&lease){l={};return NA_OK;}return NA_INVALID_HANDLE;});}
na_status NA_CALL na_weights_get_info(na_handle h,na_weights_info* out)noexcept{if(!output(out))return NA_INVALID_ARGUMENT;return with(h,[&](Context& c)->na_status{info(c,*out);return NA_OK;});}
na_status NA_CALL na_weights_get_package(na_handle h,std::uint64_t v,na_weight_package* out)noexcept{if(!output(out))return NA_INVALID_ARGUMENT;return with(h,[&](Context& c)->na_status{auto p=version(c,v);if(!p)return NA_NOT_FOUND;*out=*p;return NA_OK;});}
na_status NA_CALL na_weights_close(na_handle h)noexcept{return safe([&]()->na_status{std::lock_guard<std::mutex> l(registry_mutex);for(auto& e:registry)if(e.id==h&&h){auto c=e.context;std::lock_guard<std::mutex> g(c->mutex);for(auto& lease:c->leases)if(lease.id)return NA_BUSY;c->closed=true;e.id=0;e.context.reset();return NA_OK;}return NA_INVALID_HANDLE;});}
}
#else
namespace native_agent::learning {
na_status save_weights(na_handle h,snapshot::Bytes& b){b.clear();return h?static_cast<na_status>(NA_UNSUPPORTED):static_cast<na_status>(NA_OK);}
na_status restore_weights(const snapshot::Bytes& b,na_handle& h){h=0;return b.empty()?static_cast<na_status>(NA_OK):static_cast<na_status>(NA_UNSUPPORTED);}
}
extern "C" {
na_status NA_CALL na_weights_seal(na_weight_package*)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_open(const na_weights_config*,na_handle* out)noexcept{if(out)*out=0;return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_register(na_handle,const na_weight_package*,na_weight_report*)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_activate(na_handle,uint64_t,uint64_t,na_weights_info*)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_rollback(na_handle,uint64_t,na_weights_info*)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_acquire(na_handle,na_handle* out)noexcept{if(out)*out=0;return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_predict(na_handle,na_handle,const na_weight_input*,na_weight_output*)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_release(na_handle,na_handle)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_get_info(na_handle,na_weights_info*)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_get_package(na_handle,uint64_t,na_weight_package*)noexcept{return NA_UNSUPPORTED;}
na_status NA_CALL na_weights_close(na_handle)noexcept{return NA_UNSUPPORTED;}
}
#endif
