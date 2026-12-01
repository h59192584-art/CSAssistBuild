#include <openvino/openvino.hpp>
#include <openvino/opsets/opset13.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using Clock=std::chrono::steady_clock;
static double ms(Clock::duration d){return std::chrono::duration<double,std::milli>(d).count();}
static double quantile(const std::vector<double>& sorted,double q){
    if(sorted.empty())throw std::invalid_argument("empty sample");
    const auto rank=static_cast<size_t>(std::ceil(q*sorted.size()));
    return sorted.at(std::max<size_t>(1,rank)-1);
}
static void report(const std::string& name,std::vector<double> values){
    std::sort(values.begin(),values.end());
    double sum=0;for(double x:values)sum+=x;
    const double mean=sum/values.size();
    double ss=0;for(double x:values)ss+=(x-mean)*(x-mean);
    std::cout<<std::fixed<<std::setprecision(4)<<name<<" n="<<values.size()
      <<" mean="<<mean<<" p50="<<quantile(values,.50)<<" p95="<<quantile(values,.95)
      <<" p99="<<quantile(values,.99)<<" max="<<values.back()
      <<" stddev="<<std::sqrt(ss/values.size())<<" ms\n";
}
static std::shared_ptr<ov::Model> make_model(size_t side){
    namespace op=ov::opset13;
    auto p=std::make_shared<op::Parameter>(ov::element::f32,ov::Shape{1,3,side,side});
    auto relu=std::make_shared<op::Relu>(p);
    auto axes=op::Constant::create(ov::element::i64,ov::Shape{2},std::vector<int64_t>{2,3});
    auto mean=std::make_shared<op::ReduceMean>(relu,axes,false);
    return std::make_shared<ov::Model>(ov::OutputVector{mean},ov::ParameterVector{p},"synthetic_image_mean");
}
static void verify(ov::Tensor t,float expected=0.25f){
    if(t.get_element_type()!=ov::element::f32||t.get_size()!=3)
        throw std::runtime_error("unexpected synthetic output");
    const float* p=t.data<float>();
    for(size_t i=0;i<3;++i)
        if(!std::isfinite(p[i])||std::abs(p[i]-expected)>0.01f)
            throw std::runtime_error("synthetic output mismatch");
}
// Separate correctness check, outside timed measurements. Ensures new inputs
// produce new results and request-owned tensor references survive destruction.
static void lifecycle_test(){
    ov::Core core;
    auto compiled=core.compile_model(make_model(32),"CPU");
    const ov::Shape inShape{1,3,32,32},outShape{1,3};
    for(int cycle=0;cycle<8;++cycle){
        ov::Tensor input(ov::element::f32,inShape),output(ov::element::f32,outShape);
        {
            auto req=compiled.create_infer_request();
            req.set_input_tensor(input);req.set_output_tensor(output);
            for(float value:{0.125f,0.75f,0.5f,0.25f}){
                std::fill_n(input.data<float>(),input.get_size(),value);
                req.infer();verify(req.get_output_tensor(),value);
            }
        }
        verify(output,0.25f);
    }
    std::cout<<"synthetic tensor lifecycle: 32 fresh-value checks passed\n";
}
static void tensor_bench(const std::string& device,size_t side,int n,std::ostream& csv){
    ov::Core core;
    auto model=make_model(side);
    auto compiled=core.compile_model(model,device);
    std::cout<<"OpenVINO device: "<<device<<"; synthetic "<<side<<" x "<<side<<"\n";
    const ov::Shape inShape{1,3,side,side},outShape{1,3};
    std::vector<float> source(3*side*side,0.25f);
    std::vector<double> all[2];
    // Independent request per block, equal warmup, ABBA order.
    const bool order[]={false,true,true,false};
    for(int block=0;block<4;++block){
        const bool reuse=order[block];
        const char* name=reuse?"reuse":"allocate";
        auto req=compiled.create_infer_request();
        ov::Tensor persistentIn(ov::element::f32,inShape),persistentOut(ov::element::f32,outShape);
        if(reuse){req.set_input_tensor(persistentIn);req.set_output_tensor(persistentOut);}
        for(int i=-10;i<n;++i){
            auto start=Clock::now();
            if(!reuse){
                req.set_input_tensor(ov::Tensor(ov::element::f32,inShape));
                req.set_output_tensor(ov::Tensor(ov::element::f32,outShape));
            }
            auto input=req.get_input_tensor();
            std::copy(source.begin(),source.end(),input.data<float>());
            req.infer();
            const double elapsed=ms(Clock::now()-start);
            verify(req.get_output_tensor());
            if(i>=0){
                all[reuse?1:0].push_back(elapsed);
                csv<<"tensor_"<<name<<','<<block<<','<<i<<','<<elapsed<<'\n';
            }
        }
    }
    report("tensor_allocate",all[0]);report("tensor_reuse",all[1]);
}
static void handoff_bench(int n,std::ostream& csv){
    std::mutex m;
    std::condition_variable cv;
    bool pending=false,stop=false;
    Clock::time_point posted;
    std::vector<double> samples;samples.reserve(n);
    std::thread consumer([&]{
        std::unique_lock<std::mutex> lock(m);
        for(;;){
            cv.wait(lock,[&]{return pending||stop;});
            if(stop&&!pending)return;
            samples.push_back(ms(Clock::now()-posted));
            pending=false;
            cv.notify_one();
        }
    });
    for(int i=0;i<n;++i){
        std::unique_lock<std::mutex> lock(m);
        cv.wait(lock,[&]{return !pending;});
        posted=Clock::now();pending=true;cv.notify_one();
        cv.wait(lock,[&]{return !pending;});
    }
    {std::lock_guard<std::mutex> lock(m);stop=true;}
    cv.notify_one();consumer.join();
    for(size_t i=0;i<samples.size();++i)csv<<"thread_handoff,0,"<<i<<','<<samples[i]<<'\n';
    report("thread_handoff",samples);
}
int main(int argc,char** argv){
    try{
        std::string device="GPU",path="offline_benchmark.csv";
        int n=100,side=640;bool self=false;
        for(int i=1;i<argc;++i){
            const std::string a=argv[i];
            if(a=="--self-test"){self=true;continue;}
            if(a=="--help"){std::cout<<"OfflineBenchmark --device GPU|CPU --side 32|256|320|416|512|640 --samples 10..2000 --csv output.csv\n";return 0;}
            if(i+1>=argc)throw std::invalid_argument("missing option value");
            const std::string v=argv[++i];
            auto integer=[&]{size_t end=0;int result=std::stoi(v,&end);if(end!=v.size())throw std::invalid_argument("invalid integer");return result;};
            if(a=="--device")device=v;else if(a=="--side")side=integer();
            else if(a=="--samples")n=integer();else if(a=="--csv")path=v;
            else throw std::invalid_argument("unknown option: "+a);
        }
        if(self){device="CPU";n=10;side=32;path="offline_self_test.csv";}
        if(device!="GPU"&&device!="CPU")throw std::invalid_argument("device must be GPU or CPU");
        if(side!=32&&side!=256&&side!=320&&side!=416&&side!=512&&side!=640)throw std::invalid_argument("unsupported synthetic image size");
        if(n<10||n>2000)throw std::invalid_argument("samples out of range");
        if(quantile({1,2,3,4},.5)!=2||quantile({1,2,3,4},.95)!=4)throw std::runtime_error("percentile self-test failed");
        std::ofstream csv(path,std::ios::trunc);
        if(!csv)throw std::runtime_error("cannot open CSV");
        csv<<std::setprecision(12)<<"test,block,sample,elapsed_ms\n";
        if(self)lifecycle_test();
        tensor_bench(device,static_cast<size_t>(side),n,csv);
        handoff_bench(self?100:10000,csv);
        csv.flush();if(!csv)throw std::runtime_error("CSV write failed");
        std::cout<<"Saved "<<path<<"\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"Benchmark failed: "<<e.what()<<'\n';return 1;}
}
