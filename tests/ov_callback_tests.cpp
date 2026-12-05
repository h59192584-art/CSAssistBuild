#include <openvino/openvino.hpp>
#include <openvino/opsets/opset8.hpp>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <array>
#include <iostream>
#include <algorithm>
#include <cmath>
int main(){
    // CPU plugin test exercises the actual OpenVINO callback API, not B580.
    try {
        ov::Core core;
        auto devices=core.get_available_devices();
        if(std::find(devices.begin(),devices.end(),"CPU")==devices.end()){std::cerr<<"CPU plugin unavailable; callback API test skipped\n";return 77;}
        auto p=std::make_shared<ov::opset8::Parameter>(ov::element::f32,ov::Shape{1,4});
        auto relu=std::make_shared<ov::opset8::Relu>(p);
        auto model=std::make_shared<ov::Model>(ov::OutputVector{relu},ov::ParameterVector{p});
        auto compiled=core.compile_model(model,"CPU");
        std::mutex mu;std::condition_variable cv;std::array<bool,8> done{};std::array<std::exception_ptr,8> errors{};
        std::array<ov::InferRequest,8> requests;for(auto& request:requests)request=compiled.create_infer_request();
        for(int id=0;id<8;++id)requests[id].set_callback([&,id](std::exception_ptr error){std::lock_guard<std::mutex> lock(mu);errors[id]=error;done[id]=true;cv.notify_all();});
        for(int round=0;round<10;++round){
            {std::lock_guard<std::mutex> lock(mu);done={};errors={};}
            for(int id=0;id<8;++id){auto t=requests[id].get_input_tensor();auto* x=t.data<float>();x[0]=-3;x[1]=static_cast<float>(round+id);x[2]=-1;x[3]=2;requests[id].start_async();}
            {std::unique_lock<std::mutex> lock(mu);if(!cv.wait_for(lock,std::chrono::seconds(5),[&]{return std::all_of(done.begin(),done.end(),[](bool v){return v;});}))throw std::runtime_error("Callback timeout");}
            for(int id=0;id<8;++id){requests[id].wait();if(errors[id])std::rethrow_exception(errors[id]);auto out=requests[id].get_output_tensor();const auto* v=out.data<float>();if(v[0]!=0||v[1]!=round+id||v[2]!=0||v[3]!=2)throw std::runtime_error("Callback output mismatch");}
        }
        std::cout<<"OpenVINO callback lifecycle test: 80 requests passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
