#pragma once
#include "pid_udp.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

struct RuntimeSettingsFile {
    PidSettings pid;
    int roi=416;
    bool crosshairEnabled=false;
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
    while(std::getline(file,line)) {
        line=runtime_config_detail::trim(line);
        if(line.empty()||line[0]=='#'||line[0]==';')continue;
        if(line.front()=='['&&line.back()==']') {
            section=runtime_config_detail::trim(line.substr(1,line.size()-2));
            continue;
        }
        const auto equal=line.find('=');
        if(equal==std::string::npos)continue;
        const auto key=runtime_config_detail::trim(line.substr(0,equal));
        const auto value=runtime_config_detail::trim(line.substr(equal+1));
        if(!key.empty())values[section+"."+key]=value;
    }
    if(file.bad()) { error="Could not read runtime_params.ini";return false; }

    RuntimeSettingsFile candidate=base;
    using namespace runtime_config_detail;
    auto d=[&](const char* key,double& v,double lo,double hi){return parseDouble(values,std::string("pid.")+key,v,lo,hi);};
    auto i=[&](const char* key,int& v,int lo,int hi){return parseInt(values,std::string("global.")+key,v,lo,hi);};
    auto b=[&](const char* key,bool& v){return parseBool(values,std::string("global.")+key,v);};
    auto pb=[&](const char* key,bool& v){return parseBool(values,std::string("pid.")+key,v);};
    if(!i("roi",candidate.roi,64,1440)||!b("crosshair_enabled",candidate.crosshairEnabled)||
       !d("kp_x",candidate.pid.kpX,-1000,1000)||!d("ki_x",candidate.pid.kiX,-1000,1000)||
       !d("kd_x",candidate.pid.kdX,-1000,1000)||!d("kp_y",candidate.pid.kpY,-1000,1000)||
       !d("ki_y",candidate.pid.kiY,-1000,1000)||!d("kd_y",candidate.pid.kdY,-1000,1000)||
       !d("deadzone",candidate.pid.deadzone,0,416)||!d("max_move",candidate.pid.maxMove,0,32767)||
       !d("smooth",candidate.pid.smooth,0,1)||
       !d("derivative_filter_ms",candidate.pid.derivativeFilterMs,1,100)||
       !d("min_confidence",candidate.pid.minConfidence,0,1)||
       !pb("prediction_enabled",candidate.pid.predictionEnabled)||
       !d("latency_comp_ms",candidate.pid.latencyCompMs,0,80)||
       !d("max_prediction_ms",candidate.pid.maxPredictionMs,0,80)||
       !d("max_lead_px",candidate.pid.maxLeadPx,0,64)||
       !d("velocity_alpha",candidate.pid.velocityAlpha,0.01,1)||
       !d("max_target_speed",candidate.pid.maxTargetSpeed,50,10000)) {
        error="A global/PID value in runtime_params.ini is outside its valid range";return false;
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