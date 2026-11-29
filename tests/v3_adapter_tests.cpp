#include <cmath>
#include <iostream>
#include <cstdlib>
#include <fstream>
#include <filesystem>
#include "../src/runtime_config.h"
static void check(bool x,const char* msg){if(!x){std::cerr<<msg<<"\n";std::exit(1);}}
int main(){
    V3Adapter v;V3Settings s;s.ffX=s.ffY=false;s.gainRate=1;s.scaleX=2;s.scaleY=1;
    v.configure(s);v.reset();const auto t=std::chrono::steady_clock::time_point{}+std::chrono::seconds(1);
    auto first=v.update(10,0,t,.01);check(first.dx==0&&first.dy==0,"original first update initializes only");
    auto second=v.update(10,0,t+std::chrono::milliseconds(10),.01);check(std::abs(second.dx-2.5)<1e-9,"V3 proportional output with scale");
    v.record(t+std::chrono::milliseconds(10),2,0);
    v.update(10,0,t+std::chrono::milliseconds(20),.01);
    check(std::abs(v.diagX().pending_px-4)<1e-9,"written motion enters original in-flight tracker");
    v.reset();auto after=v.update(10,0,t+std::chrono::milliseconds(30),.01);check(after.dx==0,"reset initializes original controller");
    check(V3Adapter::maxStepForModelInput(256)==512.0,"256 model max step");
    check(V3Adapter::maxStepForModelInput(320)==640.0,"320 model max step");
    check(V3Adapter::maxStepForModelInput(416)==832.0,"416 model max step");
    check(V3Adapter::maxStepForModelInput(0)==832.0,"invalid model size safe fallback");
    V3Adapter autoLatency;V3Settings automatic;automatic.autoLatency=true;automatic.latencyMs=50.0;
    autoLatency.configure(automatic);check(std::abs(autoLatency.effectiveLatencyMs()-50.0)<1e-9,"manual fallback before enough auto samples");
    for(int i=0;i<8;++i)autoLatency.observeSoftwareLatency(21.0);
    autoLatency.configure(automatic);check(std::abs(autoLatency.effectiveLatencyMs()-21.0)<1e-9,"auto median after warmup");
    autoLatency.observeSoftwareLatency(180.0);autoLatency.configure(automatic);
    check(std::abs(autoLatency.effectiveLatencyMs()-21.0)<1e-9,"single latency outlier rejected");
    automatic.autoLatency=false;automatic.latencyMs=47.0;autoLatency.configure(automatic);
    check(std::abs(autoLatency.effectiveLatencyMs()-47.0)<1e-9,"manual latency overrides auto");
    V3Adapter stale;automatic.autoLatency=true;automatic.latencyMs=50;
    for(int i=0;i<8;++i)stale.observeSoftwareLatency(21,t+std::chrono::milliseconds(i*10));
    stale.configure(automatic,t+std::chrono::milliseconds(70));check(stale.autoLatencyReady(),"fresh latency samples ready");
    stale.configure(automatic,t+std::chrono::seconds(3));check(!stale.autoLatencyReady()&&stale.latencySampleCount()==0&&stale.effectiveLatencyMs()==50,"expired measurements fall back");
    stale.observeSoftwareLatency(40,t+std::chrono::seconds(3));stale.configure(automatic,t+std::chrono::seconds(3));
    check(stale.latencySampleCount()==1&&!stale.autoLatencyReady()&&stale.effectiveLatencyMs()==50,"fresh warmup after pause");
    SoftwareLatencyWindow monitor;
    automatic.autoLatency=true;automatic.latencyMs=50;
    for(int i=0;i<31;++i)monitor.observe(12,t+std::chrono::milliseconds(i*10));
    auto m=monitor.snapshot(t+std::chrono::milliseconds(310));
    check(m.count==31&&m.ready()&&m.resolve(automatic)==12,"independent monitor reaches full window");
    for(int i=31;i<62;++i)monitor.observe(29,t+std::chrono::milliseconds(i*10));
    m=monitor.snapshot(t+std::chrono::milliseconds(620));
    check(m.count==31&&m.resolve(automatic)==29,"rolling monitor continues updating");
    automatic.autoLatency=false;automatic.latencyMs=23;
    check(m.resolve(automatic)==23,"manual config independent of output");
    automatic.autoLatency=true;
    m=monitor.snapshot(t+std::chrono::seconds(4));
    check(m.count==0&&!m.ready()&&m.resolve(automatic)==23,"periodic snapshot expires without new frames");
    monitor.observe(-1,t+std::chrono::seconds(4));monitor.observe(201,t+std::chrono::seconds(4));
    check(monitor.snapshot(t+std::chrono::seconds(4)).count==0,"invalid samples rejected");
    const auto iniPath=std::filesystem::temp_directory_path()/"csassist-v214-runtime-test.ini";
    {std::ofstream f(iniPath,std::ios::binary|std::ios::trunc);f<<"[pid]\nv3_auto_latency=0\nv3_latency_ms=37\n";}
    RuntimeSettingsFile baseConfig,loadedConfig;std::string configError;
    check(loadRuntimeSettingsIni(iniPath,baseConfig,loadedConfig,configError),"runtime INI latency mode parse");
    check(!loadedConfig.pid.v3.autoLatency&&std::abs(loadedConfig.pid.v3.latencyMs-37.0)<1e-9,"runtime INI manual mode values");
    {std::ofstream f(iniPath,std::ios::binary|std::ios::trunc);f<<"# empty settings\n";}
    check(!loadRuntimeSettingsIni(iniPath,baseConfig,loadedConfig,configError),"empty INI rejected");
    std::error_code removeError;std::filesystem::remove(iniPath,removeError);
    std::cout<<"V3 original adapter + V2.1.4 latency/max-step tests passed\n";
}
