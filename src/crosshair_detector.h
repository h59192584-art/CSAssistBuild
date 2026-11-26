#pragma once
// CSAssist V1.25 crosshair tracker.
// Derived from the user-supplied HSV + connected-component reference design.
// No OpenCV dependency; input pixels are packed BGR, coordinates are ROI-local.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

class CrosshairTracker {
    struct HSV { int h=0,s=0,v=0; };
    std::filesystem::path configPath_;
    bool enabled_=false,configured_=false,tracking_=false,hasAnchor_=false;
    bool sampleKeyWasDown_=false,sampling_=false;
    std::chrono::steady_clock::time_point sampleStart_{};
    uint64_t sampleB_=0,sampleG_=0,sampleR_=0,sampleCount_=0;
    HSV sample_{};
    double x_=0,y_=0,vx_=0,vy_=0,confidence_=0;
    int pixels_=0,lostFrames_=0,anchorAge_=0;
    double anchorX_=0,anchorY_=0;
    std::vector<uint8_t> mask_,visited_;
    std::vector<int> queue_;

    static HSV bgrToHsv(int b,int g,int r) {
        const double bf=b/255.0,gf=g/255.0,rf=r/255.0;
        const double mx=std::max({rf,gf,bf}),mn=std::min({rf,gf,bf}),d=mx-mn;
        double h=0;
        if(d>1e-9) {
            if(mx==rf)h=60.0*std::fmod((gf-bf)/d,6.0);
            else if(mx==gf)h=60.0*((bf-rf)/d+2.0);
            else h=60.0*((rf-gf)/d+4.0);
            if(h<0)h+=360.0;
        }
        HSV out;
        out.h=static_cast<int>(std::lround(h/2.0))%180;
        out.s=mx<=1e-9?0:static_cast<int>(std::lround(d/mx*255.0));
        out.v=static_cast<int>(std::lround(mx*255.0));
        return out;
    }
    static int hueDistance(int a,int b) {
        const int d=std::abs(a-b);return std::min(d,180-d);
    }
    bool matches(const HSV& p) const {
        // Reticles are often thin white/gray or saturated green/red. Use a
        // tighter achromatic brightness band to avoid treating the whole scene
        // as a white reticle, while keeping hue tolerance for antialiasing.
        if(sample_.s<30) return p.s<=65 && std::abs(p.v-sample_.v)<=38;
        return hueDistance(p.h,sample_.h)<=11 &&
               std::abs(p.s-sample_.s)<=90 && std::abs(p.v-sample_.v)<=80;
    }
    void loadConfig() {
        configured_=false;
        try {
            std::ifstream f(configPath_,std::ios::binary);
            int h=0,sv=0,v=0;
            if(f && (f>>h>>sv>>v) && h>=0&&h<180&&sv>=0&&sv<=255&&v>=0&&v<=255) {
                sample_={h,sv,v};configured_=true;
            }
        } catch(...) { configured_=false; }
        if(configured_) std::cout<<"[CROSSHAIR] Loaded HSV sample H/S/V="
            <<sample_.h<<"/"<<sample_.s<<"/"<<sample_.v<<std::endl;
    }
    void beginSample() {
        sampling_=true;sampleStart_=std::chrono::steady_clock::now();
        sampleB_=sampleG_=sampleR_=sampleCount_=0;
        std::cout<<"[CROSSHAIR] F8 sampling started; keep the reticle near the ROI center for 1.5s."<<std::endl;
    }
    void updateSample(const uint8_t* bgr,int w,int h) {
        // Sample a compact 25x25 center patch. A center-weighted score avoids
        // selecting bright UI/background pixels near the edge of the old 41px patch.
        int bestScore=-100000,bestB=0,bestG=0,bestR=0;
        const int cx=w/2,cy=h/2;
        for(int yy=std::max(0,cy-12);yy<std::min(h,cy+13);++yy) {
            for(int xx=std::max(0,cx-12);xx<std::min(w,cx+13);++xx) {
                const size_t i=(static_cast<size_t>(yy)*w+xx)*3;
                const HSV c=bgrToHsv(bgr[i],bgr[i+1],bgr[i+2]);
                if(c.v<70)continue;
                if(c.s<25&&c.v<165)continue;
                const double distance=std::hypot(static_cast<double>(xx-cx),static_cast<double>(yy-cy));
                const int score=(c.s>=25?c.s*2:0)+c.v-static_cast<int>(distance*7.0);
                if(score>bestScore){bestScore=score;bestB=bgr[i];bestG=bgr[i+1];bestR=bgr[i+2];}
            }
        }
        if(bestScore>=0){sampleB_+=bestB;sampleG_+=bestG;sampleR_+=bestR;++sampleCount_;}
        if(std::chrono::steady_clock::now()-sampleStart_<std::chrono::milliseconds(1500))return;
        sampling_=false;
        if(sampleCount_==0){std::cerr<<"[CROSSHAIR] F8 sample failed: no suitable pixels near ROI center."<<std::endl;return;}
        sample_=bgrToHsv(static_cast<int>(sampleB_/sampleCount_),
                         static_cast<int>(sampleG_/sampleCount_),
                         static_cast<int>(sampleR_/sampleCount_));
        try {
            std::ofstream f(configPath_,std::ios::binary|std::ios::trunc);
            if(!f){std::cerr<<"[CROSSHAIR] Cannot save HSV config."<<std::endl;return;}
            f<<sample_.h<<" "<<sample_.s<<" "<<sample_.v<<"\n";
            configured_=f.good();
        } catch(...) { configured_=false; }
        tracking_=false;hasAnchor_=false;lostFrames_=0;anchorAge_=0;vx_=vy_=0;
        std::cout<<"[CROSSHAIR] Sample saved H/S/V="<<sample_.h<<"/"<<sample_.s<<"/"<<sample_.v
                 <<" | achromatic="<<(sample_.s<30?"yes":"no")
                 <<" | config=crosshair_hsv.dat"<<std::endl;
    }
public:
    bool initialize(const std::filesystem::path& path) {
        configPath_=path;loadConfig();
        return true;
    }
    void setEnabled(bool enabled) {
        enabled_=enabled;tracking_=false;hasAnchor_=false;lostFrames_=0;anchorAge_=0;
        vx_=vy_=0;sampling_=false;sampleKeyWasDown_=false;
    }
    void update(const uint8_t* bgr,int w,int h,double& outX,double& outY) {
        outX=w*0.5;outY=h*0.5;
        if(!enabled_||!bgr||w<=0||h<=0)return;
        const bool keyDown=(GetAsyncKeyState(VK_F8)&0x8000)!=0;
        if(keyDown&&!sampleKeyWasDown_)beginSample();
        sampleKeyWasDown_=keyDown;
        if(sampling_){updateSample(bgr,w,h);if(sampling_)return;}
        if(!configured_)return;

        const size_t n=static_cast<size_t>(w)*h;
        if(mask_.size()!=n){mask_.assign(n,0);visited_.assign(n,0);queue_.reserve(n);}
        else {std::fill(mask_.begin(),mask_.end(),0);std::fill(visited_.begin(),visited_.end(),0);}
        const double predX=tracking_?x_+vx_:(hasAnchor_&&anchorAge_<30?anchorX_:w*0.5);
        const double predY=tracking_?y_+vy_:(hasAnchor_&&anchorAge_<30?anchorY_:h*0.5);
        const int radius=tracking_?72:(hasAnchor_?std::min(std::max(w,h),80+anchorAge_*6):80);
        const double maxCandidateDistance=tracking_?55.0:std::max(50.0,radius*0.65);
        const int x0=std::max(0,static_cast<int>(predX)-radius),x1=std::min(w-1,static_cast<int>(predX)+radius);
        const int y0=std::max(0,static_cast<int>(predY)-radius),y1=std::min(h-1,static_cast<int>(predY)+radius);
        for(int yy=y0;yy<=y1;++yy)for(int xx=x0;xx<=x1;++xx){
            const size_t i=(static_cast<size_t>(yy)*w+xx);
            const size_t p=i*3;
            if(matches(bgrToHsv(bgr[p],bgr[p+1],bgr[p+2])))mask_[i]=1;
        }

        double sumX=0,sumY=0;int total=0,minX=w,minY=h,maxX=-1,maxY=-1;
        for(int yy=y0;yy<=y1;++yy)for(int xx=x0;xx<=x1;++xx){
            const size_t start=static_cast<size_t>(yy)*w+xx;
            if(!mask_[start]||visited_[start])continue;
            queue_.clear();queue_.push_back(static_cast<int>(start));visited_[start]=1;
            size_t q=0;int area=0,cminX=w,cminY=h,cmaxX=-1,cmaxY=-1;double sx=0,sy=0;
            while(q<queue_.size()){
                const int idx=queue_[q++],px=idx%w,py=idx/w;++area;sx+=px;sy+=py;
                cminX=std::min(cminX,px);cminY=std::min(cminY,py);cmaxX=std::max(cmaxX,px);cmaxY=std::max(cmaxY,py);
                for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
                    if(dx==0&&dy==0)continue;
                    const int nx=px+dx,ny=py+dy;
                    if(nx<x0||nx>x1||ny<y0||ny>y1)continue;
                    const size_t ni=static_cast<size_t>(ny)*w+nx;
                    if(mask_[ni]&&!visited_[ni]){visited_[ni]=1;queue_.push_back(static_cast<int>(ni));}
                }
            }
            if(area<1||area>250)continue;
            const double cx=sx/area,cy=sy/area,dx=cx-predX,dy=cy-predY;
            if(dx*dx+dy*dy>maxCandidateDistance*maxCandidateDistance)continue;
            total+=area;sumX+=sx;sumY+=sy;
            minX=std::min(minX,cminX);minY=std::min(minY,cminY);maxX=std::max(maxX,cmaxX);maxY=std::max(maxY,cmaxY);
        }
        // Thin antialiased reticles can contain only a few pixels. The old
        // >=4px + >=3px bounding-box gate rejected one-pixel crosshair strokes.
        const bool plausible=total>=3&&total<=500&&maxX-minX>=2&&maxY-minY>=2&&
            maxX-minX<=90&&maxY-minY<=90;
        if(plausible){
            const double obsX=sumX/total,obsY=sumY/total;
            const double errX=obsX-predX,errY=obsY-predY;
            const double alpha=0.78,beta=0.22;
            if(!tracking_){x_=obsX;y_=obsY;vx_=vy_=0;}
            else {x_=predX+alpha*errX;y_=predY+alpha*errY;vx_+=beta*errX;vy_+=beta*errY;}
            tracking_=true;hasAnchor_=true;lostFrames_=0;anchorAge_=0;anchorX_=x_;anchorY_=y_;
            pixels_=total;confidence_=std::clamp(0.45+std::min(1.0,total/40.0)*0.35,0.0,0.95);
            outX=x_;outY=y_;
        } else {
            ++lostFrames_;++anchorAge_;
            if(tracking_&&lostFrames_<=2){x_=predX;y_=predY;outX=x_;outY=y_;confidence_*=0.65;}
            else {tracking_=false;pixels_=0;confidence_=0.0;if(anchorAge_>=30)hasAnchor_=false;}
        }
    }
    bool tracking() const { return tracking_; }
    bool configured() const { return configured_; }
    bool sampling() const { return sampling_; }
    int lostFrames() const { return lostFrames_; }
    double confidence() const { return confidence_; }
    int pixelCount() const { return pixels_; }
    int sampleHue() const { return sample_.h; }
    int sampleSaturation() const { return sample_.s; }
    int sampleValue() const { return sample_.v; }
};