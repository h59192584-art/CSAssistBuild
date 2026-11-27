#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#define CL_CALL __stdcall
#else
#include <dlfcn.h>
#define CL_CALL
#endif
// Minimal OpenCL 1.2 ABI, dynamically loaded; no SDK or external headers.
using H=void*; using I=int32_t; using U=uint32_t; using Q=uint64_t; using S=size_t;
using Clock=std::chrono::steady_clock;
constexpr S N=1024*768;
struct CL {
#ifdef _WIN32
 HMODULE lib=LoadLibraryExW(L"OpenCL.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
#else
 H lib=dlopen("libOpenCL.so.1",RTLD_NOW|RTLD_LOCAL);
#endif
 template<class T>T sym(const char* n){
#ifdef _WIN32
  auto p=GetProcAddress(lib,n);
#else
  auto p=dlsym(lib,n);
#endif
  if(!p)throw std::runtime_error(std::string("Missing OpenCL symbol: ")+n);
  return reinterpret_cast<T>(p);
 }
#define F(ret,n,...) using n##T=ret(CL_CALL*)(__VA_ARGS__); n##T n=nullptr;
 F(I,clGetPlatformIDs,U,H*,U*)
 F(I,clGetDeviceIDs,H,Q,U,H*,U*)
 F(I,clGetDeviceInfo,H,U,S,void*,S*)
 F(H,clCreateContext,const intptr_t*,U,const H*,void*,void*,I*)
 F(H,clCreateCommandQueue,H,H,Q,I*)
 F(H,clCreateBuffer,H,Q,S,void*,I*)
 F(H,clCreateProgramWithSource,H,U,const char**,const S*,I*)
 F(I,clBuildProgram,H,U,const H*,const char*,void*,void*)
 F(I,clGetProgramBuildInfo,H,H,U,S,void*,S*)
 F(H,clCreateKernel,H,const char*,I*)
 F(I,clSetKernelArg,H,U,S,const void*)
 F(I,clEnqueueWriteBuffer,H,H,U,S,S,const void*,U,const H*,H*)
 F(I,clEnqueueReadBuffer,H,H,U,S,S,void*,U,const H*,H*)
 F(I,clEnqueueNDRangeKernel,H,H,U,const S*,const S*,const S*,U,const H*,H*)
 F(I,clGetEventProfilingInfo,H,U,S,void*,S*)
 F(I,clFinish,H)
 F(I,clReleaseEvent,H) F(I,clReleaseKernel,H) F(I,clReleaseProgram,H)
 F(I,clReleaseMemObject,H) F(I,clReleaseCommandQueue,H) F(I,clReleaseContext,H)
#undef F
 CL(){if(!lib)throw std::runtime_error("OpenCL loader unavailable; install a supported GPU driver.");try{
#define L(n) n=sym<n##T>(#n);
 L(clGetPlatformIDs) L(clGetDeviceIDs) L(clGetDeviceInfo) L(clCreateContext) L(clCreateCommandQueue) L(clCreateBuffer) L(clCreateProgramWithSource) L(clBuildProgram) L(clGetProgramBuildInfo) L(clCreateKernel) L(clSetKernelArg) L(clEnqueueWriteBuffer) L(clEnqueueReadBuffer) L(clEnqueueNDRangeKernel) L(clGetEventProfilingInfo) L(clFinish) L(clReleaseEvent) L(clReleaseKernel) L(clReleaseProgram) L(clReleaseMemObject) L(clReleaseCommandQueue) L(clReleaseContext)
#undef L
 }catch(...){close();throw;}}
 void close(){if(lib){
#ifdef _WIN32
 FreeLibrary(lib);
#else
 dlclose(lib);
#endif
 lib=nullptr;}}
 ~CL(){close();}
};
void ck(I e,const char* where){if(e!=0)throw std::runtime_error(std::string(where)+" failed: "+std::to_string(e));}
struct Owned {H h; I(CL_CALL* release)(H); Owned(H v,I(CL_CALL* f)(H)):h(v),release(f){} ~Owned(){if(h)release(h);} Owned(const Owned&)=delete; Owned& operator=(const Owned&)=delete;};
std::vector<U> make_data(S n){std::vector<U> x(n);uint32_t s=1234567;for(auto& v:x){s=s*1664525u+1013904223u;v=(s>>16)&255u;}return x;}
std::vector<U> reference(const std::vector<U>& x){std::vector<U> y(x.size());for(S i=0;i<x.size();i++)y[i]=((x[i]^90u)+(x[(i+1)%x.size()]^90u))/2u;return y;}
double quantile(std::vector<double> x,double p){if(x.empty())throw std::runtime_error("No samples");std::sort(x.begin(),x.end());double v=p*(x.size()-1);S lo=(S)v,hi=std::min(lo+1,x.size()-1);return x[lo]+(x[hi]-x[lo])*(v-lo);}
void selftest(){if(reference({0,255,90})!=std::vector<U>{127,82,45}||make_data(8)!=make_data(8)||quantile({1,3,5},.5)!=3||quantile({0,100},.95)!=95)throw std::runtime_error("Self-test failed");std::cout<<"PASS: deterministic input, CPU reference, quantiles. GPU not tested.\n";}
std::string info(CL& a,H d,U key){S n=0;ck(a.clGetDeviceInfo(d,key,0,nullptr,&n),"device info size");std::string s(n,'\0');ck(a.clGetDeviceInfo(d,key,n,s.data(),nullptr),"device info");if(!s.empty()&&s.back()=='\0')s.pop_back();return s;}
struct Sample {double wall=0,device=0,wait=0;};
const char* kernels=R"CLC(
__kernel void stage_a(__global const uint* x,__global uint* y){size_t i=get_global_id(0);y[i]=x[i]^90u;}
__kernel void stage_b(__global const uint* x,__global uint* y,uint n){size_t i=get_global_id(0);y[i]=(x[i]+x[(i+1)%n])/2u;}
)CLC";
int run(){CL a;U np=0;I pe=a.clGetPlatformIDs(0,nullptr,&np);if(pe==-1001||(!pe&&!np))throw std::runtime_error("No OpenCL platforms detected; install GPU driver.");ck(pe,"enumerate platforms");std::vector<H> platforms(np);ck(a.clGetPlatformIDs(np,platforms.data(),nullptr),"platform list");std::vector<H> devices;for(H p:platforms){U n=0;I e=a.clGetDeviceIDs(p,4,0,nullptr,&n);if(e==-1)continue;ck(e,"GPU count");std::vector<H> v(n);ck(a.clGetDeviceIDs(p,4,n,v.data(),nullptr),"GPU list");devices.insert(devices.end(),v.begin(),v.end());}if(devices.empty())throw std::runtime_error("No OpenCL GPU found; no CPU fallback.");H d=devices[0];for(H t:devices)if(info(a,t,0x102B).find("B580")!=std::string::npos){d=t;break;}std::cout<<"GPU: "<<info(a,d,0x102B)<<" | Driver: "<<info(a,d,0x102D)<<"\n";I e=0;
 Owned c(a.clCreateContext(nullptr,1,&d,nullptr,nullptr,&e),a.clReleaseContext);ck(e,"context");Owned q(a.clCreateCommandQueue(c.h,d,2,&e),a.clReleaseCommandQueue);ck(e,"profiling queue");
 Owned x(a.clCreateBuffer(c.h,1,N*sizeof(U),nullptr,&e),a.clReleaseMemObject);ck(e,"buffer x");Owned y(a.clCreateBuffer(c.h,1,N*sizeof(U),nullptr,&e),a.clReleaseMemObject);ck(e,"buffer y");Owned z(a.clCreateBuffer(c.h,1,N*sizeof(U),nullptr,&e),a.clReleaseMemObject);ck(e,"buffer z");
 Owned p(a.clCreateProgramWithSource(c.h,1,&kernels,nullptr,&e),a.clReleaseProgram);ck(e,"program");e=a.clBuildProgram(p.h,1,&d,"-cl-std=CL1.2",nullptr,nullptr);if(e){S n=0;a.clGetProgramBuildInfo(p.h,d,0x1183,0,nullptr,&n);std::string s(n,'\0');if(n)a.clGetProgramBuildInfo(p.h,d,0x1183,n,s.data(),nullptr);std::cerr<<s<<'\n';ck(e,"build kernels");}
 Owned ka(a.clCreateKernel(p.h,"stage_a",&e),a.clReleaseKernel);ck(e,"kernel a");Owned kb(a.clCreateKernel(p.h,"stage_b",&e),a.clReleaseKernel);ck(e,"kernel b");U nn=(U)N;ck(a.clSetKernelArg(ka.h,0,sizeof(H),&x.h),"arg a0");ck(a.clSetKernelArg(ka.h,1,sizeof(H),&y.h),"arg a1");ck(a.clSetKernelArg(kb.h,0,sizeof(H),&y.h),"arg b0");ck(a.clSetKernelArg(kb.h,1,sizeof(H),&z.h),"arg b1");ck(a.clSetKernelArg(kb.h,2,sizeof(U),&nn),"arg b2");
 auto input=make_data(N), expected=reference(input);std::vector<U> intermediate(N),out(N);const S bytes=N*sizeof(U),global=N;
 auto once=[&](bool roundtrip){struct Events{CL& a;std::vector<H> v;~Events(){for(H h:v)if(h)a.clReleaseEvent(h);}H* next(){v.push_back(nullptr);return &v.back();}} events{a,{}};auto start=Clock::now();try{
 ck(a.clEnqueueWriteBuffer(q.h,x.h,0,0,bytes,input.data(),0,nullptr,events.next()),"upload");ck(a.clEnqueueNDRangeKernel(q.h,ka.h,1,nullptr,&global,nullptr,0,nullptr,events.next()),"stage a");
 if(roundtrip){ck(a.clEnqueueReadBuffer(q.h,y.h,1,0,bytes,intermediate.data(),0,nullptr,events.next()),"intermediate download");ck(a.clEnqueueWriteBuffer(q.h,y.h,0,0,bytes,intermediate.data(),0,nullptr,events.next()),"intermediate upload");}
 ck(a.clEnqueueNDRangeKernel(q.h,kb.h,1,nullptr,&global,nullptr,0,nullptr,events.next()),"stage b");ck(a.clEnqueueReadBuffer(q.h,z.h,1,0,bytes,out.data(),0,nullptr,events.next()),"download");
 Sample s;s.wall=std::chrono::duration<double,std::milli>(Clock::now()-start).count();for(H h:events.v){Q submit=0,st=0,end=0;ck(a.clGetEventProfilingInfo(h,0x1281,sizeof(Q),&submit,nullptr),"profile submit");ck(a.clGetEventProfilingInfo(h,0x1282,sizeof(Q),&st,nullptr),"profile start");ck(a.clGetEventProfilingInfo(h,0x1283,sizeof(Q),&end,nullptr),"profile end");if(end<st||st<submit)throw std::runtime_error("Invalid device timestamp order");s.device+=(end-st)/1e6;s.wait+=(st-submit)/1e6;}
 if(out!=expected)throw std::runtime_error("GPU output differs from CPU reference");
 return s;
 }catch(...){a.clFinish(q.h);throw;}};
 for(int i=0;i<3;i++){once(true);once(false);}std::vector<double> wall[2];std::ofstream f("gpu_pipeline_samples.csv");if(!f)throw std::runtime_error("Cannot write CSV");f<<"pair,mode,wall_ms,event_execution_sum_ms,event_submit_to_start_sum_ms\n";for(int i=0;i<30;i++)for(int j=0;j<2;j++){int mode=(i+j)%2;auto s=once(mode==0);wall[mode].push_back(s.wall);f<<i<<','<<(mode==0?"roundtrip":"resident")<<','<<s.wall<<','<<s.device<<','<<s.wait<<'\n';}f.close();if(!f)throw std::runtime_error("CSV write failed");std::cout<<std::fixed<<std::setprecision(3);for(int j=0;j<2;j++)std::cout<<(j==0?"Host intermediate roundtrip":"Device-resident intermediate")<<": P50="<<quantile(wall[j],.5)<<" ms P95="<<quantile(wall[j],.95)<<" ms P99="<<quantile(wall[j],.99)<<" ms\n";std::cout<<"Verified all 60 measured results against CPU reference.\nCSV: gpu_pipeline_samples.csv\n";return 0;}
int main(int argc,char** argv){try{if(argc==2&&std::string(argv[1])=="--self-test"){selftest();return 0;}if(argc!=1)throw std::runtime_error("Only --self-test is supported.");selftest();return run();}catch(const std::exception& e){std::cerr<<"ERROR: "<<e.what()<<"\n";return 1;}}
