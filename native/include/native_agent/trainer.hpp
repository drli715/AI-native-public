#pragma once
#include "learning.h"
namespace native_agent::training {
// Application-side extension, not an STL/virtual-object C ABI. A replacement
// trainer returns a sealed numeric package for independent core evaluation.
class Trainer {
public:
    virtual ~Trainer()=default;
    virtual na_status train(const na_training_request&,na_weight_package&) noexcept=0;
};
class LinearSgdTrainer final:public Trainer {
public:
    na_status train(const na_training_request& r,na_weight_package& p) noexcept override { return na_trainer_train(&r,&p); }
};
}
