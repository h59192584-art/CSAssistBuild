#pragma once
#include "pid_udp.h"
#include "crosshair_detector.h"
#include "resource_governor.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

struct RuntimeClassHotkey {
    int virtualKey=0;
    int modifiers=0; // bit 0=Ctrl, bit 1=Shift, bit 2=Alt
};
struct RuntimeSettingsFile {
    PidSettings pid;
    std::array<RuntimeClassHotkey,7> classHotkeys{};
    RuntimeClassHotkey crosshairSampleHotkey{0x77,0}; // default F8
    RuntimeClassHotkey deviceOutputHotkey{}; // startup-only; populated from --assist-hotkey
    int revision=0;
    int roi=416;
    bool crosshairEnabled=false;
    int idleInferenceFps=180;
    int activeInferenceFps=180;
    CrosshairSettings crosshair;
    ResourceGovernorSettings resource;
    // Live-applied aim/trigger block (see [trigger] in runtime_params.ini).
    bool triggerEnabled=false;
    double triggerZonePct=35.0;
    int triggerDelayMs=30,triggerHoldMs=40,triggerCooldownMs=120;
    RuntimeClassHotkey triggerHotkey{};
    int aimRadiusPx=0;
    // [lock] sticky selection block.
    int lockHoldMs=250,lockMemoryMs=120,lockJumpPx=80,lockRadiusPx=90,lockAcquireFrames=1;
    bool smartPriority=false;
    int smartHeadMinPx=12;
    int recoilPxPerFrame=6,recoilHoldMs=140;
    bool triggerAnyZone=true;
    bool headProxy=true;
    double headProxyRatio=12.0; // percent of the body box height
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
inline bool parseClassHotkey(std::string value,RuntimeClassHotkey& output) {
    value=trim(std::move(value));
    std::transform(value.begin(),value.end(),value.begin(),
        [](unsigned char c){return static_cast<char>(std::toupper(c));});
    if(value.empty()||value=="NONE") {output={};return true;}
    std::vector<std::string> parts;
    size_t begin=0;
    while(begin<=value.size()) {
        const size_t pos=value.find('+',begin);
        parts.push_back(trim(value.substr(begin,pos==std::string::npos?std::string::npos:pos-begin)));
        if(pos==std::string::npos)break;
        begin=pos+1;
    }
    if(parts.empty()||parts.back().empty())return false;
    RuntimeClassHotkey candidate;
    for(size_t i=0;i+1<parts.size();++i) {
        int bit=0;
        if(parts[i]=="CTRL"||parts[i]=="CONTROL")bit=1;
        else if(parts[i]=="SHIFT")bit=2;
        else if(parts[i]=="ALT")bit=4;
        else return false;
        if(candidate.modifiers&bit)return false;
        candidate.modifiers|=bit;
    }
    const std::string& key=parts.back();
    if(key.size()==1&&key[0]>='A'&&key[0]<='Z')candidate.virtualKey=key[0];
    else if(key.size()==1&&key[0]>='0'&&key[0]<='9')candidate.virtualKey=key[0];
    else if(key.size()>=2&&key[0]=='F') {
        int number=0;
        try {size_t used=0;number=std::stoi(key.substr(1),&used);if(used!=key.size()-1)return false;}
        catch(...) {return false;}
        if(number<1||number>12)return false;
        candidate.virtualKey=0x70+number-1;
    } else if(key.rfind("NUMPAD",0)==0&&key.size()==7&&key[6]>='0'&&key[6]<='9')
        candidate.virtualKey=0x60+(key[6]-'0');
    else if(key=="SPACE")candidate.virtualKey=0x20;
    else if(key=="TAB")candidate.virtualKey=0x09;
    else if(key=="ENTER")candidate.virtualKey=0x0D;
    else if(key=="BACKSPACE")candidate.virtualKey=0x08;
    else if(key=="HOME")candidate.virtualKey=0x24;
    else if(key=="END")candidate.virtualKey=0x23;
    else if(key=="INSERT")candidate.virtualKey=0x2D;
    else if(key=="DELETE")candidate.virtualKey=0x2E;
    else if(key=="PAGEUP")candidate.virtualKey=0x21;
    else if(key=="PAGEDOWN")candidate.virtualKey=0x22;
    else if(key=="LEFT")candidate.virtualKey=0x25;
    else if(key=="UP")candidate.virtualKey=0x26;
    else if(key=="RIGHT")candidate.virtualKey=0x27;
    else if(key=="DOWN")candidate.virtualKey=0x28;
    else return false;
    if(candidate.virtualKey==0x1B||
       candidate.virtualKey==0x74||candidate.virtualKey==0x75||
       candidate.virtualKey=='S'||candidate.virtualKey=='D'||
       candidate.virtualKey=='1'||candidate.virtualKey=='2'||candidate.virtualKey=='3'||
       (candidate.virtualKey==0x73&&(candidate.modifiers&4))||
       (candidate.virtualKey==0x2E&&(candidate.modifiers&5)==5))return false;
    output=candidate;return true;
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
    if(values.empty()) { error="runtime_params.ini has no settings";return false; }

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
       !d("v3_kp_x",candidate.pid.v3.kpX,0.01,1.5)||!d("v3_kp_y",candidate.pid.v3.kpY,0.01,1.5)||
       !d("v3_scale_x",candidate.pid.v3.scaleX,0.01,10)||!d("v3_scale_y",candidate.pid.v3.scaleY,0.01,10)||
       !d("v3_latency_ms",candidate.pid.v3.latencyMs,0,200)||!d("v3_downstream_latency_ms",candidate.pid.v3.downstreamLatencyMs,0,200)||!pb("v3_auto_latency",candidate.pid.v3.autoLatency)||!d("v3_predict_ms",candidate.pid.v3.predictMs,0,60)||
       !d("v3_gain_rate",candidate.pid.v3.gainRate,0.01,1)||!d("v3_max_step",candidate.pid.v3.maxStep,1,1280)||
       !pb("v3_ff_x",candidate.pid.v3.ffX)||!pb("v3_ff_y",candidate.pid.v3.ffY)||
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
    // [trigger] is optional so an older runtime_params.ini keeps loading.
    {
        auto optInt=[&](const char* key,int& out,int lo,int hi) {
            if(values.find(key)==values.end())return true;
            return parseInt(values,key,out,lo,hi);
        };
        auto optDouble=[&](const char* key,double& out,double lo,double hi) {
            if(values.find(key)==values.end())return true;
            return parseDouble(values,key,out,lo,hi);
        };
        auto optBool=[&](const char* key,bool& out) {
            if(values.find(key)==values.end())return true;
            return parseBool(values,key,out);
        };
        if(!optBool("trigger.enabled",candidate.triggerEnabled)||
           !optDouble("trigger.zone",candidate.triggerZonePct,5.0,100.0)||
           !optInt("trigger.delay",candidate.triggerDelayMs,0,500)||
           !optInt("trigger.hold",candidate.triggerHoldMs,10,500)||
           !optInt("trigger.cooldown",candidate.triggerCooldownMs,0,2000)||
           !optInt("trigger.aim_radius",candidate.aimRadiusPx,0,10000)) {
            error="A [trigger] value in runtime_params.ini is outside its valid range";
            return false;
        }
        if(values.find("trigger.any_zone")!=values.end()&&
           !parseBool(values,"trigger.any_zone",candidate.triggerAnyZone)) {
            error="trigger.any_zone must be 0 or 1";
            return false;
        }
        const auto triggerHotkeyIt=values.find("trigger.hotkey");
        if(triggerHotkeyIt!=values.end()&&!triggerHotkeyIt->second.empty()&&
           !parseClassHotkey(triggerHotkeyIt->second,candidate.triggerHotkey)) {
            error="Invalid trigger hotkey; use Ctrl/Shift/Alt + A-Z, 0, 4-9, F1-F12 or navigation keys";
            return false;
        }
        if(triggerHotkeyIt!=values.end()&&triggerHotkeyIt->second.empty())
            candidate.triggerHotkey=RuntimeClassHotkey{};
    }
    {
        auto optInt=[&](const char* key,int& out,int lo,int hi) {
            if(values.find(key)==values.end())return true;
            return parseInt(values,key,out,lo,hi);
        };
        if(!optInt("lock.hold_ms",candidate.lockHoldMs,0,1000)||
           !optInt("lock.memory_ms",candidate.lockMemoryMs,0,500)||
           !optInt("lock.jump_px",candidate.lockJumpPx,10,400)||
           !optInt("lock.radius_px",candidate.lockRadiusPx,0,400)||
           !optInt("lock.acquire_frames",candidate.lockAcquireFrames,1,3)||
           !optInt("lock.smart_head_min_px",candidate.smartHeadMinPx,4,80)||
           !optInt("lock.recoil_px",candidate.recoilPxPerFrame,0,60)||
           !optInt("lock.recoil_hold_ms",candidate.recoilHoldMs,0,400)) {
            error="A [lock] value in runtime_params.ini is outside its valid range";
            return false;
        }
        if(values.find("lock.smart_priority")!=values.end()&&
           !parseBool(values,"lock.smart_priority",candidate.smartPriority)) {
            error="lock.smart_priority must be 0 or 1";
            return false;
        }
        if(values.find("lock.head_proxy")!=values.end()&&
           !parseBool(values,"lock.head_proxy",candidate.headProxy)) {
            error="lock.head_proxy must be 0 or 1";
            return false;
        }
        if(values.find("lock.head_proxy_ratio")!=values.end()&&
           !parseDouble(values,"lock.head_proxy_ratio",candidate.headProxyRatio,1.0,40.0)) {
            error="lock.head_proxy_ratio must be between 1 and 40";
            return false;
        }
    }
    const auto sampleHotkeyIt=values.find("crosshair.sample_hotkey");
    if(sampleHotkeyIt!=values.end()&&!parseClassHotkey(sampleHotkeyIt->second,candidate.crosshairSampleHotkey)) {
        error="Invalid crosshair sample hotkey; use Ctrl/Shift/Alt + A-Z, 0-9, F1-F12 or navigation keys";
        return false;
    }
    for(size_t classId=0;classId<candidate.pid.classes.size();++classId) {
        auto& c=candidate.pid.classes[classId];
        const std::string prefix="classes.class"+std::to_string(classId)+"_";
        const auto hotkeyIt=values.find(prefix+"hotkey");
        if(hotkeyIt!=values.end()&&!parseClassHotkey(hotkeyIt->second,candidate.classHotkeys[classId])) {
            error="Invalid class"+std::to_string(classId)+" hotkey; use Ctrl/Shift/Alt + A-Z, 0, 4-9, F1-F12 or navigation keys";
            return false;
        }
        if(!parseBool(values,prefix+"enabled",c.enabled)||
           !parseInt(values,prefix+"priority",c.priority,1,1000)||
           !parseDouble(values,prefix+"x",c.xRatio,0,1)||
           !parseDouble(values,prefix+"y",c.yRatio,0,1)||
           !parseDouble(values,prefix+"confidence",c.minConfidence,0,1)) {
            error="Invalid class"+std::to_string(classId)+" value in runtime_params.ini";return false;
        }
    }
    if(candidate.crosshairSampleHotkey.virtualKey&&candidate.deviceOutputHotkey.virtualKey&&
       candidate.crosshairSampleHotkey.virtualKey==candidate.deviceOutputHotkey.virtualKey) {
        error="Crosshair sample hotkey uses the same main key as the device-output hotkey";
        return false;
    }
    if(candidate.crosshairSampleHotkey.virtualKey) {
        for(size_t classIndex=0;classIndex<candidate.classHotkeys.size();++classIndex) {
            const auto& key=candidate.classHotkeys[classIndex];
            if(key.virtualKey==candidate.crosshairSampleHotkey.virtualKey&&key.modifiers==candidate.crosshairSampleHotkey.modifiers) {
                error="Crosshair sample hotkey conflicts with class"+std::to_string(classIndex);
                return false;
            }
        }
    }
    for(size_t classIndex=0;classIndex<candidate.classHotkeys.size();++classIndex) {
        const auto& a=candidate.classHotkeys[classIndex];
        if(!a.virtualKey)continue;
        for(size_t j=classIndex+1;j<candidate.classHotkeys.size();++j) {
            const auto& other=candidate.classHotkeys[j];
            if(a.virtualKey==other.virtualKey&&a.modifiers==other.modifiers) {
                error="Duplicate class hotkey assigned to class"+std::to_string(classIndex)+" and class"+std::to_string(j);
                return false;
            }
        }
    }
    result=std::move(candidate);
    error.clear();
    return true;
}