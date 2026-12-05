// Standalone offline inference executor and benchmark.
// No screen capture, game integration, device control, or networking.
#include <openvino/openvino.hpp>
#include <openvino/opsets/opset13.hpp>
#include <openvino/runtime/properties.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
static double ms(Time a, Time b) {
    return std::chrono::duration<double, std::milli>(b-a).count();
}
static void require(bool ok, const char* message) {
    if(!ok) throw std::runtime_error(message);
}
static bool floating(ov::element::Type type) {
    return type == ov::element::f32 || type == ov::element::f16;
}
static std::vector<float> snapshot(const ov::Tensor& t) {
    require(floating(t.get_element_type()), "output must be FP32 or FP16");
    std::vector<float> result(t.get_size());
    if(t.get_element_type() == ov::element::f32)
        std::copy_n(t.data<const float>(), result.size(), result.data());
    else {
        const auto* p=t.data<const ov::float16>();
        for(size_t i=0;i<result.size();++i) result[i]=static_cast<float>(p[i]);
    }
    for(float x:result) require(std::isfinite(x), "nonfinite reference");
    return result;
}
static void check(const ov::Tensor& t, const std::vector<float>& ref) {
    require(t.get_size()==ref.size() && floating(t.get_element_type()), "output contract changed");
    const auto f32=t.get_element_type()==ov::element::f32?t.data<const float>():nullptr;
    const auto f16=f32?nullptr:t.data<const ov::float16>();
    for(size_t i=0;i<ref.size();++i) {
        const float x=f32?f32[i]:static_cast<float>(f16[i]);
        require(std::isfinite(x) && std::abs(x-ref[i])<=0.002f+0.002f*std::abs(ref[i]),
                "async output differs from matching synchronous reference");
    }
}
static void fill(ov::Tensor& tensor, int pattern) {
    const size_t n=tensor.get_size();
    if(tensor.get_element_type()==ov::element::f32) {
        auto* p=tensor.data<float>();
        for(size_t i=0;i<n;++i) p[i]=float((i*17+size_t(pattern)*73)%251)/250.f;
    } else {
        auto* p=tensor.data<ov::float16>();
        for(size_t i=0;i<n;++i) p[i]=ov::float16(float((i*17+size_t(pattern)*73)%251)/250.f);
    }
}
struct Notice {
    bool done=false;
    std::exception_ptr error;
    Time ended;
};
struct Slot {
    ov::InferRequest request;
    ov::Tensor input;
    bool busy=false;
    int pattern=0;
    Time started;
    explicit Slot(ov::CompiledModel& compiled):
        request(compiled.create_infer_request()),
        input(compiled.input().get_element_type(),compiled.input().get_shape()) {
        request.set_input_tensor(input); // bound once, independent storage per slot
    }
};
struct Metrics {
    std::vector<double> latency, submit, wake;
    double elapsed=0;
};
static double percentile(std::vector<double> v, double p) {
    require(!v.empty(),"no timing samples");
    std::sort(v.begin(),v.end());
    double pos=(v.size()-1)*p;
    size_t i=static_cast<size_t>(pos);
    return v[i]+(v[std::min(i+1,v.size()-1)]-v[i])*(pos-i);
}
class Pool {
    // State outlives requests and their callbacks, including exceptional drain.
    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<Notice> notices_;
    std::vector<Slot> slots_;
    ov::Tensor patterns_[2];
    std::vector<float> references_[2];
public:
    Pool(ov::CompiledModel& compiled, size_t count):
        notices_(count), patterns_{
            ov::Tensor(compiled.input().get_element_type(),compiled.input().get_shape()),
            ov::Tensor(compiled.input().get_element_type(),compiled.input().get_shape())} {
        auto ref=compiled.create_infer_request();
        for(int i=0;i<2;++i) {
            fill(patterns_[i],i);
            ref.set_input_tensor(patterns_[i]);
            ref.infer();
            references_[i]=snapshot(ref.get_output_tensor());
        }
        bool distinct=false;
        for(size_t i=0;i<references_[0].size();++i) {
            const auto a=references_[0][i], b=references_[1][i];
            if(std::abs(a-b)>0.002f+0.002f*std::abs(a)) { distinct=true; break; }
        }
        std::cout<<"reference_patterns_distinct="<<(distinct?1:0)<<"\n";
        slots_.reserve(count);
        for(size_t i=0;i<count;++i) {
            slots_.emplace_back(compiled);
            slots_.back().request.set_callback([this,i](std::exception_ptr e) {
                const auto ended=Clock::now();
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    notices_[i]={true,e,ended};
                }
                cv_.notify_one();
            });
        }
    }
    Pool(const Pool&)=delete;
    Pool& operator=(const Pool&)=delete;
    ~Pool(){drain();}
    void drain() noexcept {
        for(auto& s:slots_) if(s.busy) {
            try{s.request.wait();}catch(...){}
            s.busy=false;
        }
    }
    Metrics execute(size_t jobs, bool async, bool validate) {
        require(jobs>0,"zero jobs");
        Metrics m;
        m.latency.reserve(jobs);m.submit.reserve(jobs);m.wake.reserve(jobs);
        const auto start=Clock::now();
        try {
            if(!async) {
                auto& s=slots_.front();
                for(size_t i=0;i<jobs;++i) {
                    const int p=int(i%2);
                    std::memcpy(s.input.data(),patterns_[p].data(),s.input.get_byte_size());
                    auto t=Clock::now();
                    s.request.infer();
                    const auto end=Clock::now();
                    m.latency.push_back(ms(t,end));
                    if(validate)check(s.request.get_output_tensor(),references_[p]);
                }
            } else {
                size_t sent=0,done=0;
                while(done<jobs) {
                    for(size_t i=0;i<slots_.size()&&sent<jobs;++i) {
                        auto& s=slots_[i];
                        if(s.busy)continue;
                        // Alternate every reuse of each slot, not just globally.
                        s.pattern^=1;
                        std::memcpy(s.input.data(),patterns_[s.pattern].data(),s.input.get_byte_size());
                        {std::lock_guard<std::mutex> lock(mutex_);notices_[i]={};}
                        s.busy=true;
                        s.started=Clock::now();
                        s.request.start_async();
                        m.submit.push_back(ms(s.started,Clock::now()));
                        ++sent;
                    }
                    size_t index=0;
                    Notice notice;
                    {
                        std::unique_lock<std::mutex> lock(mutex_);
                        const auto ready=[&] {
                            return std::any_of(notices_.begin(),notices_.end(),[](const Notice& n){return n.done;});
                        };
                        cv_.wait(lock,ready);
                        // Select a completed slot, not the earliest submitted request.
                        const auto it=std::find_if(notices_.begin(),notices_.end(),[](const Notice& n){return n.done;});
                        index=size_t(it-notices_.begin());notice=*it;*it={};
                    }
                    auto& s=slots_[index];
                    require(s.busy,"completion for idle slot");
                    const auto awake=Clock::now();
                    s.request.wait(); // only after notification; drain callback before reuse
                    if(notice.error)std::rethrow_exception(notice.error);
                    m.latency.push_back(ms(s.started,notice.ended));
                    m.wake.push_back(ms(notice.ended,awake));
                    if(validate)check(s.request.get_output_tensor(),references_[s.pattern]);
                    s.busy=false;
                    ++done;
                }
            }
        } catch(...) {drain();throw;}
        m.elapsed=ms(start,Clock::now());
        return m;
    }
};
static void report(const char* mode,size_t requests,const Metrics& m) {
    require(m.elapsed>0,"invalid measurement");
    std::cout<<std::fixed<<std::setprecision(4)
        <<"mode="<<mode<<" requests="<<requests<<" count="<<m.latency.size()
        <<" wall_ms="<<m.elapsed<<" samples_per_sec="<<1000.0*m.latency.size()/m.elapsed
        <<" request_p50_ms="<<percentile(m.latency,.50)
        <<" request_p95_ms="<<percentile(m.latency,.95)
        <<" request_p99_ms="<<percentile(m.latency,.99);
    if(!m.submit.empty())std::cout<<" submit_p95_ms="<<percentile(m.submit,.95)
                                <<" callback_to_consumer_p95_ms="<<percentile(m.wake,.95);
    std::cout<<"\n";
}
static std::shared_ptr<ov::Model> synthetic(ov::element::Type output) {
    using namespace ov::opset13;
    auto x=std::make_shared<Parameter>(ov::element::f32,ov::Shape{1,128});
    auto c=Constant::create(ov::element::f32,ov::Shape{}, {0.125f});
    auto y=std::make_shared<Add>(x,c);
    auto z=std::make_shared<Convert>(y,output);
    return std::make_shared<ov::Model>(ov::OutputVector{z},ov::ParameterVector{x},"offline_numeric");
}
static void run(ov::Core& core,const std::shared_ptr<ov::Model>& model,
                const std::string& device,bool throughput,size_t count,size_t jobs) {
    require(model->inputs().size()==1&&model->outputs().size()==1,"one input/output required");
    require(model->input().get_partial_shape().is_static()&&model->output().get_partial_shape().is_static(),
            "static shapes required");
    require(floating(model->input().get_element_type())&&floating(model->output().get_element_type()),
            "FP32/FP16 tensors required");
    const size_t in=ov::shape_size(model->input().get_shape());
    const size_t out=ov::shape_size(model->output().get_shape());
    require(in>0&&out>0&&in<=16777216&&out<=16777216,"tensor size outside laboratory limits");
    ov::AnyMap config{ov::hint::performance_mode(throughput?ov::hint::PerformanceMode::THROUGHPUT:ov::hint::PerformanceMode::LATENCY)};
    const auto t=Clock::now();
    auto compiled=core.compile_model(model,device,config);
    const auto compileMs=ms(t,Clock::now());
    const auto optimal=compiled.get_property(ov::optimal_number_of_infer_requests);
    if(count==0)count=std::clamp<size_t>(optimal,1,16);
    require(count>=1&&count<=16,"requests must be 1..16");
    require((in+out)*4*(count+3)<=512ull*1024*1024,"host memory estimate exceeds 512 MiB");
    std::cout<<"device="<<device<<" full_name="<<core.get_property(device,ov::device::full_name)
             <<" hint="<<(throughput?"THROUGHPUT":"LATENCY")<<" recommended="<<optimal
             <<" selected="<<count<<" compile_ms="<<compileMs<<"\n";
    Pool pool(compiled,count);
    const size_t warmup=std::max<size_t>(8,count*4);
    // Both paths validate all warmup and measured outputs. This is a verified
    // host pipeline measurement, not raw device kernel latency.
    pool.execute(warmup,false,true);
    report("sync",1,pool.execute(jobs,false,true));
    pool.execute(warmup,true,true);
    report("async",count,pool.execute(jobs,true,true));
    std::cout<<"validated=1\n";
}
int wmain(int argc,wchar_t** argv) {
    try {
        ov::Core core;
        if(argc==2&&std::wstring(argv[1])==L"--self-test") {
            for(auto output:{ov::element::f32,ov::element::f16}) {
                for(size_t n:{1,2,4,8}) {
                    run(core,synthetic(output),"CPU",false,n,32);
                    if(n==2||n==8)run(core,synthetic(output),"CPU",true,n,32);
                }
            }
            return 0;
        }
        if(argc!=6) {
            std::cerr<<"Usage: OpenVinoAsyncLab.exe model.onnx|model.xml CPU|GPU|GPU.0 latency|throughput auto|1..16 jobs\n";
            return 2;
        }
        const std::wstring dw=argv[2],hw=argv[3],nw=argv[4],jw=argv[5];
        require(dw==L"CPU"||dw==L"GPU"||dw==L"GPU.0","explicit CPU/GPU device required");
        require(hw==L"latency"||hw==L"throughput","invalid performance hint");
        auto number=[](const std::wstring& s) {
            require(!s.empty()&&s.size()<=5&&s.find_first_not_of(L"0123456789")==std::wstring::npos,"invalid numeric argument");
            return static_cast<size_t>(std::stoul(s));
        };
        const size_t n=nw==L"auto"?0:number(nw),jobs=number(jw);
        require((nw==L"auto"||n>0)&&n<=16&&jobs>=1&&jobs<=10000,"numeric argument outside limits");
        const std::filesystem::path path(argv[1]);
        require(std::filesystem::is_regular_file(path),"local model required");
        std::string device(dw.begin(),dw.end());
        run(core,core.read_model(path),device,hw==L"throughput",n,jobs);
        return 0;
    }catch(const std::exception& e){std::cerr<<"ERROR: "<<e.what()<<"\n";return 1;}
}
