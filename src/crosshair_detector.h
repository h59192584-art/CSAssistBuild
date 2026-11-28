#pragma once
// CSAssist V1.29 crosshair color detector + bounded temporal tracker.
// Supports packed BGR and WGC BGRA directly; no per-frame BGR conversion buffer.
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
#include <vector>

struct CrosshairSettings {
    // 0 = sampled HSV (configurable hotkey), 1 = manual HSV range, 2 = manual RGB distance.
    int colorMode=0;
    int searchRadius=36;
    int minPixels=3;
    int hMin=0,hMax=179,sMin=100,sMax=255,vMin=100,vMax=255;
    int rgbR=0,rgbG=255,rgbB=0;
    int rgbTolerance=45;
    int sampleHotkeyVirtualKey=VK_F8;
    int sampleHotkeyModifiers=0; // bit 0=Ctrl, bit 1=Shift, bit 2=Alt
};

class CrosshairTracker {
    struct HSV { int h=0,s=0,v=0; };
    struct Component { double x=0,y=0;int area=0,minX=0,minY=0,maxX=0,maxY=0;double distance2=0; };
    std::filesystem::path configPath_;
    CrosshairSettings settings_{};
    bool enabled_=false,configured_=false,tracking_=false,hasAnchor_=false;
    bool sampleRequested_=false,sampling_=false;
    std::chrono::steady_clock::time_point sampleStart_{};
    uint64_t sampleB_=0,sampleG_=0,sampleR_=0,sampleCount_=0;
    HSV sample_{};
    double x_=0,y_=0,vx_=0,vy_=0,confidence_=0;
    int pixels_=0,lostFrames_=0,anchorAge_=0;
    double anchorX_=0,anchorY_=0;
    std::vector<uint8_t> mask_,visited_;
    std::vector<int> queue_;
    std::vector<Component> candidates_;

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
    static bool hueInRange(int h,int lo,int hi) {
        return lo<=hi ? (h>=lo&&h<=hi) : (h>=lo||h<=hi);
    }
    bool matches(int b,int g,int r) const {
        if(settings_.colorMode==1) {
            const HSV p=bgrToHsv(b,g,r);
            return hueInRange(p.h,settings_.hMin,settings_.hMax) &&
                p.s>=settings_.sMin&&p.s<=settings_.sMax&&
                p.v>=settings_.vMin&&p.v<=settings_.vMax;
        }
        if(settings_.colorMode==2) {
            const int dr=r-settings_.rgbR,dg=g-settings_.rgbG,db=b-settings_.rgbB;
            const int tolerance2=settings_.rgbTolerance*settings_.rgbTolerance;
            return dr*dr+dg*dg+db*db<=tolerance2;
        }
        const HSV p=bgrToHsv(b,g,r);
        // Sampled mode keeps a tighter brightness range for white/gray reticles.
        if(sample_.s<30) return p.s<=65 && std::abs(p.v-sample_.v)<=38;
        return hueDistance(p.h,sample_.h)<=11 &&
            std::abs(p.s-sample_.s)<=90 && std::abs(p.v-sample_.v)<=80;
    }
    void loadConfig() {
        configured_=settings_.colorMode!=0;
        try {
            std::ifstream f(configPath_,std::ios::binary);
            int h=0,s=0,v=0;
            if(f&&(f>>h>>s>>v)&&h>=0&&h<180&&s>=0&&s<=255&&v>=0&&v<=255) {
                sample_={h,s,v};configured_=true;
            }
        } catch(...) { if(settings_.colorMode==0)configured_=false; }
        if(configured_&&settings_.colorMode==0)
            std::cout<<"[CROSSHAIR] Loaded sampled HSV="<<sample_.h<<"/"<<sample_.s<<"/"<<sample_.v<<std::endl;
    }
    void beginSample() {
        sampling_=true;sampleStart_=std::chrono::steady_clock::now();
        sampleB_=sampleG_=sampleR_=sampleCount_=0;
        std::cout<<"[CROSSHAIR] Configured sampling hotkey pressed; keep the reticle in the center patch for 1.5s."<<std::endl;
    }
    void updateSample(const uint8_t* pixels,int w,int h,int channels) {
        int bestScore=-100000,bestB=0,bestG=0,bestR=0;
        const int cx=w/2,cy=h/2;
        for(int yy=std::max(0,cy-12);yy<std::min(h,cy+13);++yy) {
            for(int xx=std::max(0,cx-12);xx<std::min(w,cx+13);++xx) {
                const size_t i=(static_cast<size_t>(yy)*w+xx)*channels;
                const HSV c=bgrToHsv(pixels[i],pixels[i+1],pixels[i+2]);
                if(c.v<70||(c.s<25&&c.v<165))continue;
                const int dx=xx-cx,dy=yy-cy;
                const int score=(c.s>=25?c.s*2:0)+c.v-static_cast<int>(std::sqrt(dx*dx+dy*dy)*7.0);
                if(score>bestScore){bestScore=score;bestB=pixels[i];bestG=pixels[i+1];bestR=pixels[i+2];}
            }
        }
        if(bestScore>=0){sampleB_+=bestB;sampleG_+=bestG;sampleR_+=bestR;++sampleCount_;}
        if(std::chrono::steady_clock::now()-sampleStart_<std::chrono::milliseconds(1500))return;
        sampling_=false;
        if(sampleCount_==0){std::cerr<<"[CROSSHAIR] Color sample failed: no suitable pixels near ROI center."<<std::endl;return;}
        sample_=bgrToHsv(static_cast<int>(sampleB_/sampleCount_),
            static_cast<int>(sampleG_/sampleCount_),static_cast<int>(sampleR_/sampleCount_));
        settings_.colorMode=0;
        try {
            std::ofstream f(configPath_,std::ios::binary|std::ios::trunc);
            if(!f){std::cerr<<"[CROSSHAIR] Cannot save HSV config."<<std::endl;return;}
            f<<sample_.h<<" "<<sample_.s<<" "<<sample_.v<<"\n";
            configured_=f.good();
        } catch(...) { configured_=false; }
        resetTracking();
        std::cout<<"[CROSSHAIR] Sample saved HSV="<<sample_.h<<"/"<<sample_.s<<"/"<<sample_.v<<std::endl;
    }
    void resetTracking() {
        tracking_=false;hasAnchor_=false;lostFrames_=0;anchorAge_=0;
        vx_=vy_=0;pixels_=0;confidence_=0;
    }
    void updateCore(const uint8_t* pixels,int w,int h,int channels,double& outX,double& outY) {
        outX=w*0.5;outY=h*0.5;
        if(!enabled_||!pixels||w<=0||h<=0||(channels!=3&&channels!=4))return;
        const bool ctrl=(GetAsyncKeyState(VK_LCONTROL)&0x8000)||(GetAsyncKeyState(VK_RCONTROL)&0x8000);
        const bool shift=(GetAsyncKeyState(VK_LSHIFT)&0x8000)||(GetAsyncKeyState(VK_RSHIFT)&0x8000);
        const bool alt=(GetAsyncKeyState(VK_LMENU)&0x8000)||(GetAsyncKeyState(VK_RMENU)&0x8000);
        const int modifiers=(ctrl?1:0)|(shift?2:0)|(alt?4:0);
        const bool keyDown=settings_.sampleHotkeyVirtualKey>0&&
            modifiers==settings_.sampleHotkeyModifiers&&
            (GetAsyncKeyState(settings_.sampleHotkeyVirtualKey)&0x8000)!=0;
        if(keyDown&&!sampleKeyWasDown_&&settings_.colorMode==0)beginSample();
        sampleKeyWasDown_=keyDown;
        if(sampling_){updateSample(pixels,w,h,channels);if(sampling_)return;}
        if(!configured_)return;

        const double predX=tracking_?x_+vx_:(hasAnchor_&&anchorAge_<30?anchorX_:w*0.5);
        const double predY=tracking_?y_+vy_:(hasAnchor_&&anchorAge_<30?anchorY_:h*0.5);
        const int radius=std::clamp(settings_.searchRadius,4,200);
        const int x0=std::max(0,static_cast<int>(std::floor(predX))-radius);
        const int x1=std::min(w-1,static_cast<int>(std::ceil(predX))+radius);
        const int y0=std::max(0,static_cast<int>(std::floor(predY))-radius);
        const int y1=std::min(h-1,static_cast<int>(std::ceil(predY))+radius);
        const int rw=x1-x0+1,rh=y1-y0+1;
        if(rw<=0||rh<=0)return;
        const size_t regionPixels=static_cast<size_t>(rw)*rh;
        if(mask_.size()!=regionPixels)mask_.resize(regionPixels);
        if(visited_.size()!=regionPixels)visited_.resize(regionPixels);
        if(queue_.capacity()<regionPixels)queue_.reserve(regionPixels);
        if(candidates_.capacity()<16)candidates_.reserve(16);
        std::fill(mask_.begin(),mask_.end(),0);
        std::fill(visited_.begin(),visited_.end(),0);
        const double radius2=static_cast<double>(radius)*radius;
        for(int ry=0;ry<rh;++ry) {
            const int yy=y0+ry;
            for(int rx=0;rx<rw;++rx) {
                const int xx=x0+rx,dx=static_cast<int>(std::lround(xx-predX));
                const int dy=static_cast<int>(std::lround(yy-predY));
                if(static_cast<double>(dx*dx+dy*dy)>radius2)continue;
                const size_t p=(static_cast<size_t>(yy)*w+xx)*channels;
                if(matches(pixels[p],pixels[p+1],pixels[p+2]))
                    mask_[static_cast<size_t>(ry)*rw+rx]=1;
            }
        }

        // Choose a compact cluster around the best candidate instead of averaging
        // every matching pixel in the search circle (the V2 failure mode for UI noise).
        candidates_.clear();
        for(int ry=0;ry<rh;++ry)for(int rx=0;rx<rw;++rx) {
            const size_t start=static_cast<size_t>(ry)*rw+rx;
            if(!mask_[start]||visited_[start])continue;
            queue_.clear();queue_.push_back(static_cast<int>(start));visited_[start]=1;
            size_t q=0;int area=0,minX=w,minY=h,maxX=-1,maxY=-1;double sx=0,sy=0;
            while(q<queue_.size()) {
                const int idx=queue_[q++],px=idx%rw,py=idx/rw,xx=x0+px,yy=y0+py;
                ++area;sx+=xx;sy+=yy;minX=std::min(minX,xx);minY=std::min(minY,yy);
                maxX=std::max(maxX,xx);maxY=std::max(maxY,yy);
                for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                    if(dx==0&&dy==0)continue;
                    const int nx=px+dx,ny=py+dy;
                    if(nx<0||nx>=rw||ny<0||ny>=rh)continue;
                    const size_t ni=static_cast<size_t>(ny)*rw+nx;
                    if(mask_[ni]&&!visited_[ni]){visited_[ni]=1;queue_.push_back(static_cast<int>(ni));}
                }
            }
            if(area<1||area>250)continue;
            const double cx=sx/area,cy=sy/area,dx=cx-predX,dy=cy-predY;
            const double d2=dx*dx+dy*dy;
            if(d2>radius2*0.81)continue;
            if(maxX-minX>radius*2||maxY-minY>radius*2)continue;
            candidates_.push_back({cx,cy,area,minX,minY,maxX,maxY,d2});
        }

        bool plausible=false;
        double obsX=predX,obsY=predY;
        int total=0,minX=w,minY=h,maxX=-1,maxY=-1;
        if(!candidates_.empty()) {
            const auto best=std::min_element(candidates_.begin(),candidates_.end(),[](const auto& a,const auto& b){
                const double sa=a.distance2-std::min(a.area,40)*0.8;
                const double sb=b.distance2-std::min(b.area,40)*0.8;
                return sa<sb;
            });
            const double clusterRadius=std::max(8.0,radius*0.35),clusterRadius2=clusterRadius*clusterRadius;
            double sx=0,sy=0;
            for(const auto& c:candidates_) {
                const double dx=c.x-best->x,dy=c.y-best->y;
                if(dx*dx+dy*dy>clusterRadius2)continue;
                total+=c.area;sx+=c.x*c.area;sy+=c.y*c.area;
                minX=std::min(minX,c.minX);minY=std::min(minY,c.minY);
                maxX=std::max(maxX,c.maxX);maxY=std::max(maxY,c.maxY);
            }
            const int boxW=maxX-minX+1,boxH=maxY-minY+1;
            plausible=total>=std::clamp(settings_.minPixels,1,100)&&total<=500&&
                boxW>=2&&boxH>=2&&boxW<=radius*2+1&&boxH<=radius*2+1;
            if(plausible){obsX=sx/total;obsY=sy/total;}
        }
        if(plausible) {
            const double errX=obsX-predX,errY=obsY-predY;
            const double alpha=tracking_?0.78:1.0,beta=0.22;
            if(!tracking_){x_=obsX;y_=obsY;vx_=vy_=0;}
            else {x_=predX+alpha*errX;y_=predY+alpha*errY;vx_+=beta*errX;vy_+=beta*errY;}
            tracking_=true;hasAnchor_=true;lostFrames_=0;anchorAge_=0;
            anchorX_=x_;anchorY_=y_;pixels_=total;
            const double density=std::min(1.0,static_cast<double>(total)/40.0);
            confidence_=std::clamp(0.55+density*0.4,0.0,0.98);
            outX=x_;outY=y_;
        } else {
            ++lostFrames_;++anchorAge_;
            if(tracking_&&lostFrames_<=2) {
                x_=predX;y_=predY;outX=x_;outY=y_;confidence_*=0.60;
            } else {
                tracking_=false;pixels_=0;confidence_=0.0;
                if(anchorAge_>=30)hasAnchor_=false;
            }
        }
    }
public:
    bool initialize(const std::filesystem::path& path) { configPath_=path;loadConfig();return true; }
    void setSettings(const CrosshairSettings& value) {
        CrosshairSettings next=value;
        next.colorMode=std::clamp(next.colorMode,0,2);
        next.searchRadius=std::clamp(next.searchRadius,4,200);
        next.minPixels=std::clamp(next.minPixels,1,100);
        next.hMin=std::clamp(next.hMin,0,179);next.hMax=std::clamp(next.hMax,0,179);
        next.sMin=std::clamp(next.sMin,0,255);next.sMax=std::clamp(next.sMax,0,255);
        next.vMin=std::clamp(next.vMin,0,255);next.vMax=std::clamp(next.vMax,0,255);
        next.rgbR=std::clamp(next.rgbR,0,255);next.rgbG=std::clamp(next.rgbG,0,255);
        next.rgbB=std::clamp(next.rgbB,0,255);next.rgbTolerance=std::clamp(next.rgbTolerance,0,442);
        const bool changed=next.colorMode!=settings_.colorMode||next.searchRadius!=settings_.searchRadius||
            next.minPixels!=settings_.minPixels||next.hMin!=settings_.hMin||next.hMax!=settings_.hMax||
            next.sMin!=settings_.sMin||next.sMax!=settings_.sMax||next.vMin!=settings_.vMin||
            next.vMax!=settings_.vMax||next.rgbR!=settings_.rgbR||next.rgbG!=settings_.rgbG||
            next.rgbB!=settings_.rgbB||next.rgbTolerance!=settings_.rgbTolerance||
            next.sampleHotkeyVirtualKey!=settings_.sampleHotkeyVirtualKey||
            next.sampleHotkeyModifiers!=settings_.sampleHotkeyModifiers;
        settings_=next;
        if(changed){sampleKeyWasDown_=false;sampling_=false;}
        if(settings_.colorMode!=0)configured_=true;
        else if(!sample_.s&&!sample_.v)configured_=false;
        if(changed)resetTracking();
    }
    const CrosshairSettings& settings() const { return settings_; }
    void setEnabled(bool enabled) {
        enabled_=enabled;sampling_=false;sampleRequested_=false;resetTracking();
    }
    void reset() { resetTracking(); }\n    void requestSample() { if(enabled_&&settings_.colorMode==0&&!sampling_)sampleRequested_=true; }
    void update(const uint8_t* bgr,int w,int h,double& outX,double& outY) { updateCore(bgr,w,h,3,outX,outY); }
    void updateBgra(const uint8_t* bgra,int w,int h,double& outX,double& outY) { updateCore(bgra,w,h,4,outX,outY); }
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