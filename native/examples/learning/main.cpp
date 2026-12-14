#include "training_fixture.hpp"
#include "native_agent/trainer.hpp"
#include <future>
#include <iostream>
#include <iomanip>
int main(){try{
    using native_agent_c::Learning;auto cfg=learning_example::config();auto q=learning_example::request();auto h=Learning::open(cfg);auto before=Learning::add(h,q.initial);auto info=Learning::activate(h,1,0);auto lease=Learning::acquire(h);
    auto worker=std::async(std::launch::async,[&]{native_agent::training::LinearSgdTrainer trainer;na_weight_package p{};native_agent_c::check(trainer.train(q,p));return p;});auto p=worker.get();auto after=Learning::add(h,p);
    na_weight_input x{};x.struct_size=sizeof(x);x.feature_count=2;x.features[0]=0.5;x.features[1]=-0.3;
    info=Learning::activate(h,2,info.generation);auto fresh=Learning::acquire(h);auto y=Learning::predict(h,fresh,x);auto old=Learning::predict(h,lease,x);info=Learning::rollback(h,info.generation);auto back=Learning::acquire(h);auto restored=Learning::predict(h,back,x);
    if(before.mse<0.1||after.mse>0.001||old.value!=0||y.version!=2||restored.version!=1||restored.value!=0)throw std::runtime_error("training acceptance");
    learning_example::save("initial.weights",q.initial);learning_example::save("trained.weights",p);learning_example::save("training.dataset",q.training);learning_example::save("evaluation.dataset",cfg.evaluation);learning_example::save("training.request",q);learning_example::save("weights.config",cfg);
    std::cout<<std::setprecision(17)<<"{\"status\":\"passed\",\"training_steps\":"<<p.training_steps<<",\"train_samples\":"<<q.training.sample_count<<",\"evaluation_samples\":"<<cfg.evaluation.sample_count<<",\"before_mse\":"<<before.mse<<",\"after_mse\":"<<after.mse<<",\"trained_prediction\":"<<y.value<<",\"old_lease_prediction\":"<<old.value<<",\"rollback_prediction\":"<<restored.value<<",\"weights\":["<<p.weights[0]<<','<<p.weights[1]<<"],\"bias\":"<<p.bias<<"}\n";
    Learning::release(h,lease);Learning::release(h,fresh);Learning::release(h,back);Learning::close(h);return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
