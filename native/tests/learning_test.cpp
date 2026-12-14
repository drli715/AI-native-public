#include "learning.hpp"
#include "native_agent/trainer.hpp"
#include "training_fixture.hpp"
#include "lifecycle_fixture.hpp"
#include "memory.hpp"
#include "policy.hpp"
#include <atomic>
#include <future>
#include <thread>
#include <vector>
#include <filesystem>
#include <iostream>
#include <cmath>
#include <limits>
using native_agent_c::Learning;
namespace {
unsigned checks=0;
void require(bool b,const char* message){++checks;if(!b)throw std::runtime_error(message);}
#ifdef NA_TEST_LEARNING
void weights(){
    auto cfg=learning_example::config();auto h=Learning::open(cfg);auto p=learning_example::initial();auto baseline=Learning::add(h,p);
    require(baseline.accepted&&baseline.mse>=0.1,"baseline independent evaluation");
    auto s=Learning::activate(h,1,0);require(s.generation==1&&s.active_version==1,"initial activation");
    const auto old=Learning::acquire(h);na_weight_input x{};x.struct_size=sizeof(x);x.feature_count=2;x.features[0]=0.5;x.features[1]=-0.3;
    require(Learning::predict(h,old,x).value==0,"baseline prediction");
#ifdef NA_TEST_TRAINING
    auto q=learning_example::request();native_agent::training::LinearSgdTrainer trainer;na_weight_package trained{};native_agent_c::check(trainer.train(q,trained));
    require(trained.training_steps>=1000&&trained.checksum!=p.checksum&&std::abs(trained.weights[0]-0.7)<0.001,"real SGD changed weights");
    auto badq=q;badq.epochs=10001;na_weight_package out{};require(na_trainer_train(&badq,&out)==NA_INVALID_ARGUMENT&&!out.version,"bounded training");
    badq=q;badq.training.samples[0].target=std::numeric_limits<double>::quiet_NaN();require(na_trainer_train(&badq,&out)==NA_INVALID_ARGUMENT&&!out.version,"nonfinite training refused");
    badq=q;badq.initial.checksum++;require(na_trainer_train(&badq,&out)==NA_CORRUPT_DATA&&!out.version,"training initial integrity");
#else
    na_weight_package trained=p;trained.version=2;trained.parent_version=1;trained.dataset_id=999;trained.trainer_id=2;trained.training_steps=1;trained.weights[0]=0.7;trained.weights[1]=-0.4;trained.bias=0.2;Learning::seal(trained);
    na_weight_package out{};require(na_trainer_train(nullptr,&out)==NA_UNSUPPORTED,"trainer removed independently");
#endif
    auto evaluation=Learning::add(h,trained);require(evaluation.mse<=0.001&&evaluation.parent_mse==baseline.mse,"held out improvement");
    trained.weights[0]=999;require(Learning::package(h,2).weights[0]<1,"registered copy immutable");trained=Learning::package(h,2);
    na_weight_report report{};report.struct_size=sizeof(report);require(na_weights_register(h,&trained,&report)==NA_CONFLICT&&!report.accepted,"duplicate version conflict");
    auto bad=trained;bad.version=3;bad.checksum=0;require(na_weights_register(h,&bad,&report)==NA_CORRUPT_DATA&&!report.accepted,"bad checksum");
    bad.weights[0]=-10;Learning::seal(bad);require(na_weights_register(h,&bad,&report)==NA_PERMISSION_DENIED&&!report.accepted&&report.mse>cfg.max_mse,"bad model rejected by recomputed score");
    na_weights_info state{};state.struct_size=sizeof(state);require(na_weights_activate(h,3,1,&state)==NA_NOT_FOUND&&!state.active_version,"bad model cannot activate");
    bad=trained;bad.version=3;bad.weights[0]=std::numeric_limits<double>::infinity();require(na_weights_seal(&bad)==NA_INVALID_ARGUMENT,"infinite weights refused");
    bad=trained;bad.version=3;bad.dataset_id=cfg.evaluation.dataset_id;Learning::seal(bad);require(na_weights_register(h,&bad,&report)==NA_INVALID_ARGUMENT,"heldout dataset identity cannot train");
    bad=trained;bad.version=3;bad.parent_version=55;Learning::seal(bad);require(na_weights_register(h,&bad,&report)==NA_CONFLICT,"unknown parent");
    bad=trained;bad.version=3;Learning::seal(bad);require(na_weights_register(h,&bad,&report)==NA_OK,"qualified alternative registered");
    s=Learning::activate(h,2,1);require(s.active_version==2&&s.previous_version==1,"new weight activation");
    require(Learning::predict(h,old,x).value==0&&Learning::predict(h,old,x).version==1,"old inference retains old package");
    auto fresh=Learning::acquire(h);auto prediction=Learning::predict(h,fresh,x);require(prediction.version==2&&std::abs(prediction.value-0.67)<0.001,"new lease uses new weights");
    require(na_weights_activate(h,1,1,&state)==NA_CONFLICT&&Learning::info(h).active_version==2,"generation CAS refuses stale change");
    s=Learning::rollback(h,2);require(s.active_version==1&&Learning::predict(h,fresh,x).version==2,"rollback preserves in flight new package");
    require(na_weights_close(h)==NA_BUSY,"live leases prevent close");Learning::release(h,old);Learning::release(h,fresh);
    require(na_weights_release(h,fresh)==NA_INVALID_HANDLE,"double lease release");
    std::atomic<unsigned> errors{0},predictions{0};std::vector<std::thread> threads;
    for(unsigned t=0;t<4;++t)threads.emplace_back([&]{for(unsigned i=0;i<3000;++i){na_handle l=0;if(na_weights_acquire(h,&l)){++errors;continue;}na_weight_output y{};y.struct_size=sizeof(y);if(na_weights_predict(h,l,&x,&y)||!((y.version==1&&y.value==0)||(y.version==2&&std::abs(y.value-0.67)<0.001)))++errors;else ++predictions;if(na_weights_release(h,l))++errors;}});
    for(unsigned i=0;i<1000;++i){s=Learning::activate(h,2,s.generation);s=Learning::rollback(h,s.generation);}
    for(auto& t:threads)t.join();
    require(!errors&&predictions==12000,"concurrent switch inference has complete versions");
    std::vector<na_handle> leases;for(unsigned i=0;i<32;++i)leases.push_back(Learning::acquire(h));na_handle extra=0;require(na_weights_acquire(h,&extra)==NA_BACKPRESSURE&&!extra,"lease budget");for(auto l:leases)Learning::release(h,l);
    Learning::close(h);require(na_weights_get_info(h,&state)==NA_INVALID_HANDLE,"retired context");
    std::vector<na_handle> contexts;for(unsigned i=0;i<8;++i)contexts.push_back(Learning::open(cfg));require(na_weights_open(&cfg,&extra)==NA_CAPACITY_EXCEEDED&&!extra,"bounded contexts");for(auto c:contexts)Learning::close(c);
    for(unsigned i=0;i<16;++i){h=Learning::open(cfg);std::atomic<unsigned> closed{0},invalid{0};threads.clear();for(unsigned j=0;j<4;++j)threads.emplace_back([&]{const auto rc=na_weights_close(h);if(rc==0)++closed;else if(rc==NA_INVALID_HANDLE)++invalid;});for(auto& t:threads)t.join();require(closed==1&&invalid==3,"concurrent close one owner");}
}
#ifdef NA_TEST_MEMORY_LEARNING
void memory(){
    native_agent_c::Runtime rt(8);native_agent_c::Lifecycle life(rt);auto hc=lifecycle_config();hc.manifest.max_observation_age_ns=60000000000ULL;auto host=life.attach(hc);auto session=life.session(host,{sizeof(na_session_config),2,1,0,0});auto a=life.bind(session,{sizeof(na_agent_binding),1,101,1});auto b=life.bind(session,{sizeof(na_agent_binding),1,102,2});auto obs=lifecycle_observation(rt.handle(),a,1);life.observe(a,obs);life.observe(b,lifecycle_observation(rt.handle(),b,1));
    auto path=std::filesystem::absolute(std::filesystem::path("learning-memory")/std::to_string(obs.sampled_monotonic_ns)).u8string();na_memory_config c{};c.struct_size=sizeof(c);std::strcpy(c.directory,path.c_str());native_agent_c::Memory mem(rt);mem.open(host,c);na_memory_identity id{sizeof(id),0,19,21};mem.bind(a,id);id.actor_key=22;mem.bind(b,id);
    na_memory_proposal q{sizeof(q),7,NA_SOURCE_MIMO,0,101,1,0,hc.manifest.world_generation,1,0.5};na_memory_rule rule{sizeof(rule),7,1,0,0,1};
    auto r=Learning::review(rt.handle(),a,q,rule,NA_MEMORY_ACCEPT);require(r.has_value&&r.value==0.5&&r.version==1,"accept durable memory transaction");
    r=Learning::review(rt.handle(),a,q,rule,NA_MEMORY_ACCEPT);require(r.duplicate&&r.version==1,"dedup no new transaction");
    auto changed=q;changed.value=0.6;require(na_memory_review_proposal(rt.handle(),a,&changed,&rule,1,&r)==NA_CONFLICT,"same id changed content");
    changed=q;changed.proposal_id=102;require(na_memory_review_proposal(rt.handle(),a,&changed,&rule,1,&r)==NA_CONFLICT,"old memory version");
    changed.expected_version=1;changed.source=2;require(na_memory_review_proposal(rt.handle(),a,&changed,&rule,1,&r)==NA_PERMISSION_DENIED,"source allowlist");
    changed.source=1;changed.value=2;require(na_memory_review_proposal(rt.handle(),a,&changed,&rule,1,&r)==NA_PERMISSION_DENIED,"numeric range");
    changed.world_generation++;require(na_memory_review_proposal(rt.handle(),a,&changed,&rule,2,&r)==NA_STALE_WORLD,"world validation");changed.world_generation--;
    changed.observation_sequence++;require(na_memory_review_proposal(rt.handle(),a,&changed,&rule,2,&r)==NA_STALE_OBSERVATION,"observation validation");changed.observation_sequence--;
    na_status rc=0;std::thread worker([&]{rc=na_memory_review_proposal(rt.handle(),a,&changed,&rule,2,&r);});worker.join();require(rc==NA_WRONG_THREAD,"memory commit affinity");
    r=Learning::review(rt.handle(),a,changed,rule,NA_MEMORY_REJECT);require(r.decision==2&&r.value==0.5&&r.version==2,"reject audited without active value mutation");
    require(na_memory_revoke_proposal(rt.handle(),a,7,102,2,&r)==NA_CONFLICT,"cannot undo rejected entry");
    auto next=q;next.proposal_id=103;next.expected_version=2;next.value=0.8;r=Learning::review(rt.handle(),a,next,rule,1);require(r.value==0.8&&r.version==3,"next proposal");
    require(na_memory_revoke_proposal(rt.handle(),a,7,101,3,&r)==NA_CONFLICT,"old undo cannot clobber newer value");
    r=Learning::revoke(rt.handle(),a,7,103,3);require(r.value==0.5&&r.version==4&&r.decision==3,"undo restores prior value");
    require(Learning::revoke(rt.handle(),a,7,103,3).duplicate,"undo retry idempotent");
    require(na_memory_get_review(rt.handle(),b,7,&r)==NA_NOT_FOUND&&!r.has_value,"actor isolation");
    na_memory_update raw{};raw.struct_size=sizeof(raw);raw.scope=1;std::strcpy(raw.key,"n14.7");na_memory_receipt receipt{};receipt.struct_size=sizeof(receipt);require(na_memory_put(rt.handle(),a,&raw,&receipt)==NA_PERMISSION_DENIED,"raw put cannot overwrite ledger");
    mem.close(host);mem.open(host,c);id.actor_key=21;mem.bind(a,id);r=Learning::memory(rt.handle(),a,7);require(r.value==0.5&&r.version==4,"critical reopen");
    require(Learning::review(rt.handle(),a,q,rule,1).duplicate&&Learning::revoke(rt.handle(),a,7,103,3).duplicate,"dedup and undo persisted");
    r=Learning::revoke(rt.handle(),a,7,101,4);require(!r.has_value&&r.version==5,"undo creation restores absence");
    for(unsigned i=0;i<5;++i){next=q;next.proposal_id=200+i;next.expected_version=5+i;r=Learning::review(rt.handle(),a,next,rule,2);}
    next.proposal_id=300;next.expected_version=r.version;require(na_memory_review_proposal(rt.handle(),a,&next,&rule,2,&r)==NA_CAPACITY_EXCEEDED,"bounded durable dedup history");
    life.event(host,lifecycle_event(NA_HOST_PAUSE,1,hc.manifest.world_generation));require(na_memory_revoke_proposal(rt.handle(),a,7,101,4,&r)==NA_PAUSED,"paused mutation");life.event(host,lifecycle_event(NA_HOST_RESUME,2,hc.manifest.world_generation));
    life.event(host,lifecycle_event(NA_HOST_WORLD_CHANGED,3,hc.manifest.world_generation+1));require(na_memory_get_review(rt.handle(),a,7,&r)==NA_INVALID_HANDLE,"world retirement");mem.close(host);life.detach(host);
}
#endif
#if defined(NA_TEST_TRAINING) && defined(NA_TEST_POLICIES)
void background(){
    native_agent_c::Runtime rt(8);native_agent_c::Lifecycle life(rt);native_agent_c::Policy policy(rt);auto hc=lifecycle_config();hc.manifest.max_observation_age_ns=60000000000ULL;auto host=life.attach(hc);auto session=life.session(host,{sizeof(na_session_config),2,1,0,0});auto a=life.bind(session,{sizeof(na_agent_binding),1,101,1});auto obs=lifecycle_observation(rt.handle(),a,1);life.observe(a,obs);
    na_policy_graph g{};g.struct_size=sizeof(g);g.version=1;g.node_count=1;g.nodes[0].kind=NA_POLICY_CONDITION;g.nodes[0].expected_kind=NA_INT;std::strcpy(g.nodes[0].key,"missing");policy.load(a,g);
    std::atomic<bool> running{false},done{false};std::atomic<unsigned> failures{0};auto q=learning_example::request();q.epochs=10000;
    std::thread worker([&]{running=true;for(unsigned i=0;i<8;++i){na_weight_package p{};if(na_trainer_train(&q,&p))++failures;}done=true;});
    while(!running)std::this_thread::yield();
    unsigned ticks=0;while(!done){auto r=policy.tick(a,obs);if(r.state!=NA_POLICY_FAILED)++failures;++ticks;}
    worker.join();require(ticks>=1000&&!failures,"local policies continue during real background training");std::cout<<"background local ticks: "<<ticks<<'\n';
}
#endif
#endif
}
int main(){try{
#ifdef NA_TEST_LEARNING
    weights();
#ifdef NA_TEST_MEMORY_LEARNING
    memory();
#endif
#if defined(NA_TEST_TRAINING) && defined(NA_TEST_POLICIES)
    background();
#endif
#else
    na_handle h=99;require(na_weights_open(nullptr,&h)==NA_UNSUPPORTED&&!h,"learning removed");require(na_weights_close(0)==NA_UNSUPPORTED,"learning close removed");require(na_memory_get_review(0,0,1,nullptr)==NA_UNSUPPORTED,"memory proposals removed");
#endif
    std::cout<<"learning checks passed: "<<checks<<'\n';return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<" after "<<checks<<" checks\n";return 1;}}
