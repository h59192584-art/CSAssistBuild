#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <locale>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

// JSON convention in V1.47.3: dx > 0 moves RIGHT, dx < 0 moves LEFT.
// dy > 0 remains DOWN and dy < 0 remains UP. The desktop validates the JSON
// and writes a versioned, invariant-culture numeric snapshot.
struct PuzzlePoint { double timeMs{},dx{},dy{},multiplier{1}; };
struct PuzzleTrajectory {
    double rate=1,scaleX=1,scaleY=1;
    uint64_t revision=0;
    std::vector<PuzzlePoint> points;
};
inline PuzzleTrajectory loadPuzzleTrajectory(const std::filesystem::path& path) {
    std::ifstream f(path); f.imbue(std::locale::classic());
    std::string magic;
    PuzzleTrajectory p;
    size_t count=0;
    if(!(f>>magic))throw std::runtime_error("Invalid trajectory snapshot magic");
    if(magic=="CSASSIST_TRAJECTORY_V2") {
        if(!(f>>p.revision>>p.rate>>p.scaleX>>p.scaleY>>count)||p.revision==0)
            throw std::runtime_error("Invalid trajectory snapshot V2 header");
    } else if(magic=="CSASSIST_TRAJECTORY_V1") {
        if(!(f>>p.rate>>p.scaleX>>p.scaleY>>count))
            throw std::runtime_error("Invalid trajectory snapshot V1 header");
    } else throw std::runtime_error("Unsupported trajectory snapshot version");
    if(!std::isfinite(p.rate)||p.rate<0.1||p.rate>1||
       !std::isfinite(p.scaleX)||p.scaleX<0.1||p.scaleX>3||
       !std::isfinite(p.scaleY)||p.scaleY<0.1||p.scaleY>3||
       count==0||count>100000)throw std::runtime_error("Invalid trajectory snapshot header");
    p.points.reserve(count);
    double prev=-1;
    for(size_t i=0;i<count;++i){
        PuzzlePoint x;
        if(!(f>>x.timeMs>>x.dx>>x.dy>>x.multiplier)||
           !std::isfinite(x.timeMs)||!std::isfinite(x.dx)||!std::isfinite(x.dy)||
           !std::isfinite(x.multiplier)||x.timeMs<0||x.timeMs<prev||
           x.timeMs>600000||x.multiplier<0||x.multiplier>100||
           std::abs(x.dx*x.multiplier*p.scaleX)>10000||
           std::abs(x.dy*x.multiplier*p.scaleY)>10000)
            throw std::runtime_error("Invalid trajectory snapshot point");
        prev=x.timeMs;p.points.push_back(x);
    }
    std::string extra;
    if(f>>extra)throw std::runtime_error("Unexpected trajectory snapshot data");
    return p;
}
struct PuzzleStep { int x{},y{}; };
class PuzzlePlayback {
    PuzzleTrajectory data_;
    size_t next_=0;
    double rx_=0,ry_=0,startMs_=0;
    bool ready_=false,held_=false,active_=false;
public:
    explicit PuzzlePlayback(PuzzleTrajectory data):data_(std::move(data)){}
    // Replace the immutable snapshot only while idle. Chord latch state is
    // preserved, so saving while held never retriggers or changes a live path.
    bool replaceData(PuzzleTrajectory data) {
        if(active_||data.points.empty())return false;
        data_=std::move(data);next_=0;rx_=ry_=startMs_=0.0;return true;
    }
    uint64_t revision()const{return data_.revision;}
    // Starts only after observing a neutral chord, then a new both-down edge.
    // Completion does not rearm while both buttons remain held.
    bool updateChord(bool both,bool allowed,double nowMs){
        if(!both){active_=false;held_=false;ready_=true;return false;}
        if(!allowed){active_=false;held_=true;ready_=false;return false;}
        if(!held_&&ready_){held_=true;ready_=false;active_=true;next_=0;rx_=ry_=0;startMs_=nowMs;return true;}
        held_=true;return false;
    }
    void cancel(){active_=false;ready_=false;held_=true;}
    bool active()const{return active_;}
    size_t index()const{return next_;}
    size_t count()const{return data_.points.size();}
    bool nextDue(double nowMs,PuzzleStep& out){
        if(!active_||next_>=data_.points.size())return false;
        const auto& p=data_.points[next_];
        if(nowMs-startMs_+1e-8 < p.timeMs/data_.rate)return false;
        rx_+=p.dx*p.multiplier*data_.scaleX;
        ry_+=p.dy*p.multiplier*data_.scaleY;
        out.x=static_cast<int>(std::llround(rx_));out.y=static_cast<int>(std::llround(ry_));
        rx_-=out.x;ry_-=out.y;++next_;
        if(next_==data_.points.size())active_=false;
        return true;
    }
};
