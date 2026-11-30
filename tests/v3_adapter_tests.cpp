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
    check(V3Adapter::maxStepForModelInput(512)==1024.0,"512 model max step");
    check(V3Adapter::maxStepForModelInput(640)==1280.0,"640 model max step");
    check(V3Adapter::maxStepForModelInput(0)==832.0,"invalid model size safe fallback");
    V3Adapter autoLatency;V3Settings automatic;automatic.autoLatency=true;automatic.latencyMs=50;automatic.downstreamLatencyMs=8;
    autoLatency.configure(automatic,t);check(autoLatency.effectiveLatencyMs()==50,"fallback before first valid frame");
    autoLatency.observeSoftwareLatency(21,t);autoLatency.configure(automatic,t);
    check(autoLatency.autoLatencyReady()&&autoLatency.latencySampleCount()==1&&autoLatency.effectiveLatencyMs()==29,"first sample plus downstream");
    autoLatency.observeSoftwareLatency(40,t+std::chrono::milliseconds(10));autoLatency.configure(automatic,t+std::chrono::milliseconds(10));
    check(autoLatency.effectiveLatencyMs()==48,"current frame replaces previous estimate");
    automatic.downstreamLatencyMs=12;autoLatency.configure(automatic,t+std::chrono::milliseconds(10));
    check(autoLatency.effectiveLatencyMs()==52,"downstream live parameter");
    automatic.autoLatency=false;automatic.latencyMs=47;autoLatency.configure(automatic,t+std::chrono::milliseconds(10));
    check(autoLatency.effectiveLatencyMs()==47,"manual total does not add downstream");
    automatic.autoLatency=true;automatic.latencyMs=50;automatic.downstreamLatencyMs=8;
    autoLatency.configure(automatic,t+std::chrono::seconds(3));
    check(!autoLatency.autoLatencyReady()&&autoLatency.effectiveLatencyMs()==50,"stale samples expire");
    check(SoftwareLatencyWindow::resolveFrame(automatic,195)==200,"total capped");
    check(SoftwareLatencyWindow::resolveFrame(automatic,-1)==50&&SoftwareLatencyWindow::resolveFrame(automatic,201)==50,"invalid frame fallback");
    SoftwareLatencyWindow monitor;
    for(int i=0;i<30;++i)monitor.observe(12,t+std::chrono::milliseconds(i*10));
    monitor.observe(29,t+std::chrono::milliseconds(300));
    auto m=monitor.snapshot(t+std::chrono::milliseconds(310));
    check(m.count==31&&m.ready()&&m.medianReady()&&m.medianMs==12&&m.latestMs==29&&m.resolve(automatic)==37,"median separate from current frame");
    m=monitor.snapshot(t+std::chrono::seconds(4));
    check(!m.ready()&&m.resolve(automatic)==50,"expiry fallback");
    const auto iniPath=std::filesystem::temp_directory_path()/"csassist-v214-runtime-test.ini";
    {std::ofstream f(iniPath,std::ios::binary|std::ios::trunc);f<<"[pid]\nv3_auto_latency=0\nv3_latency_ms=37\nv3_downstream_latency_ms=12.5\n";}
    RuntimeSettingsFile baseConfig,loadedConfig;std::string configError;
    check(loadRuntimeSettingsIni(iniPath,baseConfig,loadedConfig,configError),"runtime INI latency mode parse");
    check(!loadedConfig.pid.v3.autoLatency&&std::abs(loadedConfig.pid.v3.latencyMs-37.0)<1e-9&&loadedConfig.pid.v3.downstreamLatencyMs==12.5,"runtime INI manual mode values");
    {std::ofstream f(iniPath,std::ios::binary|std::ios::trunc);f<<"# empty settings\n";}
    check(!loadRuntimeSettingsIni(iniPath,baseConfig,loadedConfig,configError),"empty INI rejected");
    std::error_code removeError;std::filesystem::remove(iniPath,removeError);
    std::cout<<"V3 original adapter + V2.1.4 latency/max-step tests passed\n";
}
