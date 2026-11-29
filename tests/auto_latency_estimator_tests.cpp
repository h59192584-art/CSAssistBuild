#include "../src/auto_latency_estimator.h"
#include <cassert>
#include <cmath>
#include <iostream>

int main() {
    AutoLatencyEstimator estimator(31,25.0);
    assert(std::abs(estimator.estimateMs()-25.0)<1e-9);
    for(int i=0;i<9;++i)estimator.observe(18.0,2.0);
    assert(!estimator.snapshot().confident);
    assert(std::abs(estimator.estimateMs()-25.0)<1e-9);
    for(int i=0;i<40;++i)estimator.observe(18.0,2.0);
    assert(estimator.snapshot().confident);
    assert(std::abs(estimator.snapshot().p50Ms-20.0)<1e-9);
    assert(estimator.estimateMs()<25.0);
    const double before=estimator.estimateMs();
    estimator.observe(180.0,80.0); // isolated extreme sample
    assert(std::abs(estimator.estimateMs()-before)<0.51);
    estimator.reset(35.0);
    assert(estimator.sampleCount()==0);
    assert(std::abs(estimator.estimateMs()-35.0)<1e-9);
    std::cout<<"auto latency estimator tests passed\n";
}
