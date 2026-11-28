#pragma once
#include "pid_udp.h"
#include "crosshair_detector.h"
#include "resource_governor.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

inline bool samePidSettings(const PidSettings& a,const PidSettings& b) {
    if(a.kpX!=b.kpX||a.kiX!=b.kiX||a.kdX!=b.kdX||
       a.kpY!=b.kpY||a.kiY!=b.kiY||a.kdY!=b.kdY||
       a.deadzone!=b.deadzone||a.maxMove!=b.maxMove||
       a.directionBrake!=b.directionBrake||a.smooth!=b.smooth||
       a.derivativeFilterMs!=b.derivativeFilterMs||a.minConfidence!=b.minConfidence||
       a.predictionEnabled!=b.predictionEnabled||a.latencyCompMs!=b.latencyCompMs||
       a.maxPredictionMs!=b.maxPredictionMs||a.maxLeadPx!=b.maxLeadPx||
       a.velocityAlpha!=b.velocityAlpha||a.maxTargetSpeed!=b.maxTargetSpeed)return false;
    for(size_t i=0;i<a.classes.size();++i) {
        const auto& x=a.classes[i];const auto& y=b.classes[i];
        if(x.enabled!=y.enabled||x.priority!=y.priority||x.xRatio!=y.xRatio||
           x.yRatio!=y.yRatio||x.minConfidence!=y.minConfidence)return false;
    }
    return true;
}

struct RuntimeSettingsFile {
    PidSettings pid;
    int revision=0;
    int roi=416;
    bool crosshairEnabled=false;
    int idleInferenceFps=180;
    int activeInferenceFps=180;
    CrosshairSettings crosshair;
    ResourceGovernorSettings resource;
};

namespace runtime_config_detail {
inline std::string trim(std::string value) {
    const auto first=value.find_first_not_of(" \t\r\n");
    if(first==std::string::npos)return {};
    const auto last=value.find_last_not_of(" \t\r\n");
    return value.substr(first,last-first+1);
}
inline bool parseDouble(const std::map<std::string,std::string>& values,
    const std::string& key,double& output,double minimum,double maximum) {
    const auto it=values.find(key);
    if(it==values.end())return true;
    try {
        size_t used=0;
        const double value=std::stod(it->second,&used);
        if(used!=it->second.size()||!std::isfinite(value)||value<minimum||value>maximum)
            return false;
        output=value;return true;
    } catch(...) { return false; }
}
inline bool parseInt(const std::map<std::string,std::string>& values,
    const std::string& key,int& output,int minimum,int maximum) {
    const auto it=values.find(key);
    if(it==values.end())return true;
    try {
        size_t used=0;
        const long value=std::stol(it->second,&used);
        if(used!=it->second.size()||value<minimum||value>maximum)return false;
        output=static_cast<int>(value);return true;
    } catch(...) { return false; }
}
inline bool parseBool(const std::map<std::string,std::string>& values,
    const std::string& key,bool& output) {
    int value=output?1:0;
    if(!parseInt(values,key,value,0,1))return false;
    output=value!=0;return true;
}
}

// Strict, dependency-free INI reader. All values are validated before the
// caller replaces its live settings snapshot; malformed edits never partially apply.
inline bool loadRuntimeSettingsIni(const std::filesystem::path& path,
    const RuntimeSettingsFile& base,RuntimeSettingsFile& result,std::string& error) {
    std::ifstream file(path,std::ios::binary);
    if(!file) { error="runtime_params.ini not found";return false; }
    std::map<std::string,std::string> values;
    std::string section,line;
    size_t lineNumber=0;
    while(std::getline(file,line)) {
        ++lineNumber;
        if(lineNumber==1&&line.compare(0,3,"\xef\xbb\xbf")==0)line.erase(0,3);
        if(line.size()>8192||lineNumber>4096) {error="Config exceeds size limits";return false;}
        line=runtime_config_detail::trim(line);
        if(line.empty()||line[0]=='#'||line[0]==';')continue;
        if(line.front()=='['&&line.back()==']') {
            section=runtime_config_detail::trim(line.substr(1,line.size()-2));
            if(section.empty()||section.find_first_of("[]=")!=std::string::npos){error="Invalid section at line "+std::to_string(lineNumber);return false;}
            continue;
        }
        const auto equal=line.find('=');
        if(equal==std::string::npos||section.empty()){error="Invalid setting at line "+std::to_string(lineNumber);return false;}
        const auto key=runtime_config_detail::trim(line.substr(0,equal));
        const auto value=runtime_config_detail::trim(line.substr(equal+1));
        if(key.empty()||key.find_first_of("[]")!=std::string::npos||!values.emplace(section+"."+key,value).second){error="Invalid or duplicate key at line "+std::to_string(lineNumber);return false;}
    }
    if(file.bad()) { error="Could not read runtime_params.ini";return false; }

    RuntimeSettingsFile candidate=base;
    using namespace runtime_config_detail;
    auto d=[&](const char* key,double& v,double lo,double hi){return parseDouble(values,std::string("pid.")+key,v,lo,hi);};
    auto i=[&](const char* key,int& v,int lo,int hi){return parseInt(values,std::string("global.")+key,v,lo,hi);};
    auto b=[&](const char* key,bool& v){return parseBool(values,std::string("global.")+key,v);};
    auto pb=[&](const char* key,bool& v){return parseBool(values,std::string("pid.")+key,v);};
    if(!i("revision",candidate.revision,0,2147483647)||!i("roi",candidate.roi,64,1440)||!b("crosshair_enabled",candidate.crosshairEnabled)||
       !parseInt(values,"global.idle_inference_fps",candidate.idleInferenceFps,1,180)||
       !parseInt(values,"global.active_inference_fps",candidate.activeInferenceFps,1,180)||
       !parseBool(values,"resource.enabled",candidate.resource.enabled)||
       !parseInt(values,"resource.minimum_fps",candidate.resource.minimumFps,1,180)||
       !parseInt(values,"resource.high",candidate.resource.high,1,100)||
       !parseInt(values,"resource.low",candidate.resource.low,0,99)||
       !parseInt(values,"crosshair.mode",candidate.crosshair.colorMode,0,2)||
       !parseInt(values,"crosshair.search_radius",candidate.crosshair.searchRadius,4,200)||
       !parseInt(values,"crosshair.min_pixels",candidate.crosshair.minPixels,1,100)||
       !parseInt(values,"crosshair.h_min",candidate.crosshair.hMin,0,179)||
       !parseInt(values,"crosshair.h_max",candidate.crosshair.hMax,0,179)||
       !parseInt(values,"crosshair.s_min",candidate.crosshair.sMin,0,255)||
       !parseInt(values,"crosshair.s_max",candidate.crosshair.sMax,0,255)||
       !parseInt(values,"crosshair.v_min",candidate.crosshair.vMin,0,255)||
       !parseInt(values,"crosshair.v_max",candidate.crosshair.vMax,0,255)||
       !parseInt(values,"crosshair.rgb_r",candidate.crosshair.rgbR,0,255)||
       !parseInt(values,"crosshair.rgb_g",candidate.crosshair.rgbG,0,255)||
       !parseInt(values,"crosshair.rgb_b",candidate.crosshair.rgbB,0,255)||
       !parseInt(values,"crosshair.rgb_tolerance",candidate.crosshair.rgbTolerance,0,442)||
       !d("kp_x",candidate.pid.kpX,-1000,1000)||!d("ki_x",candidate.pid.kiX,-1000,1000)||
       !d("kd_x",candidate.pid.kdX,-1000,1000)||!d("kp_y",candidate.pid.kpY,-1000,1000)||
       !d("ki_y",candidate.pid.kiY,-1000,1000)||!d("kd_y",candidate.pid.kdY,-1000,1000)||
       !d("deadzone",candidate.pid.deadzone,0,416)||!d("max_move",candidate.pid.maxMove,0,32767)||
       !d("smooth",candidate.pid.smooth,0,1)||
       !d("derivative_filter_ms",candidate.pid.derivativeFilterMs,1,100)||
       !d("min_confidence",candidate.pid.minConfidence,0,1)||
       !pb("direction_brake",candidate.pid.directionBrake)||
       !pb("prediction_enabled",candidate.pid.predictionEnabled)||
       !d("latency_comp_ms",candidate.pid.latencyCompMs,0,80)||
       !d("max_prediction_ms",candidate.pid.maxPredictionMs,0,80)||
       !d("max_lead_px",candidate.pid.maxLeadPx,0,64)||
       !d("velocity_alpha",candidate.pid.velocityAlpha,0.01,1)||
       !d("max_target_speed",candidate.pid.maxTargetSpeed,50,10000)) {
        error="A global/PID/crosshair value in runtime_params.ini is outside its valid range";return false;
    }
    if(candidate.resource.low>=candidate.resource.high) {error="GPU low threshold must be less than high threshold";return false;}
    if(candidate.crosshair.sMin>candidate.crosshair.sMax||
       candidate.crosshair.vMin>candidate.crosshair.vMax) {
        error="Crosshair S/V minimum must not exceed maximum";return false;
    }
    for(size_t classId=0;classId<candidate.pid.classes.size();++classId) {
        auto& c=candidate.pid.classes[classId];
        const std::string prefix="classes.class"+std::to_string(classId)+"_";
        if(!parseBool(values,prefix+"enabled",c.enabled)||
           !parseInt(values,prefix+"priority",c.priority,1,1000)||
           !parseDouble(values,prefix+"x",c.xRatio,0,1)||
           !parseDouble(values,prefix+"y",c.yRatio,0,1)||
           !parseDouble(values,prefix+"confidence",c.minConfidence,0,1)) {
            error="Invalid class"+std::to_string(classId)+" value in runtime_params.ini";return false;
        }
    }
    result=std::move(candidate);
    error.clear();
    return true;
}