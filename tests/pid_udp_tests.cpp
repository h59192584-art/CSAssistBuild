#include <iostream>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include "../src/pid_udp.h"
#include "../src/runtime_config.h"

static void check(bool ok,const char* message) {
    if(!ok) {
        std::cerr<<"FAILED: "<<message<<"\n";
        std::exit(10);
    }
}

int main() {
    // Pending mouse corrections are latest-sample commands, not additive
    // increments: replacing a stale queued correction must not sum it.
    {
        LatestMouseCommandSlot slot;
        slot.publish(12,-4);
        slot.publish(3,5);
        int x=0,y=0;
        check(slot.take(x,y)&&x==3&&y==5,
              "latest pending mouse correction must replace, not sum, the old correction");
        check(slot.replaced()==1,"replaced pending command should be counted");
        slot.publish(8,9);
        slot.cancel();
        check(!slot.pending()&&!slot.take(x,y),
              "cancel must suppress a stale pending mouse correction");
    }

    PidSettings settings;
    settings.kpX=0.5;
    settings.kpY=0.12;
    settings.kiX=settings.kiY=settings.kdX=settings.kdY=0.0;
    settings.deadzone=1.5;
    settings.maxMove=0.0; // no user-configured cap
    settings.smooth=1.0;

    {
        UdpPidSender sender("127.0.0.1",9,settings);

        // Centered target must not create a zero-delta datagram.
        check(sender.send(208.0,208.0,416,416)==UdpSendResult::NoMovement,
              "centered target should be suppressed");
        check(sender.lastDx()==0&&sender.lastDy()==0,"centered output should be zero");
        check(sender.packetsSent()==0,"zero movement must not call sendto");

        // Kp=0.5 and 92 px error produces 46 px with maxMove=0.
        check(sender.send(300.0,208.0,416,416)==UdpSendResult::Sent,
              "nonzero movement should be sent");
        check(sender.lastDx()==46&&sender.lastDy()==0,
              "zero max-step should mean unlimited user clamp");
        check(sender.packetsSent()==1,"exactly one nonzero datagram should be sent");
    }

    settings.maxMove=5.0;
    {
        UdpPidSender limited("127.0.0.1",9,settings);
        check(limited.send(300.0,208.0,416,416)==UdpSendResult::Sent,
              "configured max-step should still send");
        check(limited.lastDx()==5,"configured max-step should clamp to five");
        check(limited.packetsSent()==1,"one clamped nonzero datagram should be sent");
    }

    // Crosshair-relative origin: error is target minus the supplied observed reticle,
    // not a hard-coded image center.
    settings.maxMove=0.0;
    settings.kpX=0.5; settings.kpY=0.12;
    settings.smooth=1.0; settings.deadzone=0.0;
    {
        UdpPidSender crosshair("127.0.0.1",9,settings);
        check(crosshair.send(300.0,200.0,220.0,190.0)==UdpSendResult::Sent,
              "crosshair-relative nonzero movement should send");
        check(crosshair.lastDx()==40&&crosshair.lastDy()==1,
              "crosshair origin should define both axis errors");
    }

    // Anti-windup keeps a bounded output even after sustained saturation.
    settings.kpX=0.0; settings.kiX=10.0; settings.kdX=0.0;
    settings.maxMove=2.0; settings.smooth=1.0;
    BoundedPidAxis axis;
    double out=0.0;
    for(int i=0;i<2000;++i)out=axis.update(10.0,0.01,settings.kpX,settings.kiX,settings.kdX,settings);
    check(out<=2.000001&&out>=-2.000001,"anti-windup output must remain within configured limit");

    // Controller dt must follow capture timestamps rather than completion cadence.
    {
        PidSettings clockSettings;
        clockSettings.kpX=0.5;clockSettings.kpY=0.0;
        clockSettings.kiX=clockSettings.kiY=0.0;
        clockSettings.kdX=0.01;clockSettings.kdY=0.0;
        clockSettings.deadzone=0.0;clockSettings.smooth=1.0;
        UdpPidSender timed("127.0.0.1",9,clockSettings);
        const auto t0=std::chrono::steady_clock::now()-std::chrono::milliseconds(50);
        timed.send(220.0,208.0,208.0,208.0,t0);
        timed.send(230.0,208.0,208.0,208.0,t0+std::chrono::milliseconds(20));
        check(std::abs(timed.lastSampleDtMs()-20.0)<0.1,
              "PID dt must use the 20 ms capture interval");
        check(timed.lastRawX()>5.0&&timed.lastRawX()<20.0,
              "derivative contribution must use capture-time dt");
        const auto outOfOrder=timed.send(240.0,208.0,208.0,208.0,t0+std::chrono::milliseconds(10));
        check(outOfOrder==UdpSendResult::NoMovement&&timed.lastSampleDtMs()==0.0,
              "out-of-order frame must reset and suppress output");
    }

    // Timestamp-based lead is bounded and independent of inference FPS.
    {
        PidSettings predictSettings;
        predictSettings.predictionEnabled=true;
        predictSettings.velocityAlpha=1.0;
        predictSettings.latencyCompMs=8.0;
        predictSettings.maxPredictionMs=35.0;
        predictSettings.maxLeadPx=12.0;
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        auto first=predictor.update(100.0,100.0,t0,10.0,0,predictSettings);
        auto second=predictor.update(110.0,100.0,t0+std::chrono::milliseconds(10),10.0,0,predictSettings);
        check(std::abs(first.first-100.0)<1e-6,"first prediction sample must not invent velocity");
        check(std::abs(second.first-122.0)<1e-6,"lead should use measured age and clamp to maxLeadPx");
        check(std::abs(second.second-100.0)<1e-6,"stationary axis must not receive cross-axis lead");
    }

    // V1.42: generic sign reversal regression.
    {
        PidSettings cfg;cfg.deadzone=0.0;cfg.smooth=0.2;
        BoundedPidAxis legacy,guarded;
        for(int i=0;i<20;++i) {
            cfg.directionBrake=false;legacy.update(20.0,0.01,0.5,0.0,0.0,cfg);
            cfg.directionBrake=true;guarded.update(20.0,0.01,0.5,0.0,0.0,cfg);
        }
        cfg.directionBrake=false;
        const double old=legacy.update(-2.0,0.01,0.5,0.0,0.0,cfg);
        cfg.directionBrake=true;
        const double fresh=guarded.update(-2.0,0.01,0.5,0.0,0.0,cfg);
        check(old>0.0&&fresh<0.0,"optional reversal guard clears prior output");
        guarded.reset();
        check(guarded.update(0.0,0.01,0.5,0.0,0.0,cfg)==0.0,"reset and zero error suppress motion");
    }
    // V1.40: the velocity EMA has the same response after 10 ms at 100 Hz and
    // after two 5 ms updates at 200 Hz.
    {
        PidSettings predictSettings;
        predictSettings.velocityAlpha=0.35;
        predictSettings.predictionEnabled=false;
        TargetMotionPredictor at100,at200;
        const auto t0=std::chrono::steady_clock::time_point{};
        at100.update(0.0,0.0,t0,0.0,0,predictSettings);
        at100.update(10.0,0.0,t0+std::chrono::milliseconds(10),0.0,0,predictSettings);
        at200.update(0.0,0.0,t0,0.0,0,predictSettings);
        at200.update(5.0,0.0,t0+std::chrono::milliseconds(5),0.0,0,predictSettings);
        at200.update(10.0,0.0,t0+std::chrono::milliseconds(10),0.0,0,predictSettings);
        check(std::abs(at100.velocityX()-at200.velocityX())<1.0,
              "velocity EMA response should be frame-rate invariant over equal elapsed time");
        check(at100.lastHorizonMs()==0.0&&at200.lastHorizonMs()==0.0,
              "disabled prediction must report zero prediction horizon");
    }

    // Live INI parsing is atomic and supports per-class enable/priority/position.
    {
        const auto path=std::filesystem::temp_directory_path()/L"csassist_v128_runtime_test.ini";
        {
            std::ofstream f(path,std::ios::binary|std::ios::trunc);
            f<<"[global]\nrevision=42\nroi=320\ncrosshair_enabled=1\nidle_inference_fps=12\nactive_inference_fps=60\n"
             <<"[crosshair]\nmode=1\nsearch_radius=42\nmin_pixels=5\nh_min=170\nh_max=10\ns_min=140\ns_max=255\nv_min=100\nv_max=255\nrgb_r=10\nrgb_g=220\nrgb_b=20\nrgb_tolerance=32\n"
             <<"[pid]\nkp_x=0.4\nprediction_enabled=1\nlatency_comp_ms=6\n"
             <<"[classes]\nclass2_enabled=1\nclass2_priority=3\nclass2_x=0.45\nclass2_y=0.6\nclass2_confidence=0.25\n";
        }
        RuntimeSettingsFile base,loaded;std::string error;
        check(loadRuntimeSettingsIni(path,base,loaded,error),"valid runtime INI should load");
        check(loaded.revision==42,"Config revision should load");
        check(loaded.roi==320&&loaded.crosshairEnabled,"ROI and crosshair live settings should load");
        check(loaded.idleInferenceFps==12&&loaded.activeInferenceFps==60,
              "idle/active inference FPS caps should load");
        check(loaded.crosshair.colorMode==1&&loaded.crosshair.searchRadius==42&&
              loaded.crosshair.minPixels==5&&loaded.crosshair.hMin==170&&loaded.crosshair.hMax==10,
              "manual HSV crosshair settings including hue wrap should load");
        check(loaded.crosshair.rgbG==220&&loaded.crosshair.rgbTolerance==32,
              "manual RGB crosshair settings should load");
        check(std::abs(loaded.pid.kpX-0.4)<1e-9,"PID gain should load");
        check(loaded.pid.classes[2].enabled&&loaded.pid.classes[2].priority==3,
              "additional detection classes should be configurable");
        check(std::abs(loaded.pid.classes[2].xRatio-0.45)<1e-9,
              "per-class target point should load");
        const auto original=loaded;
        for(const char* invalid:{"[global]\nroi=256\nroi=320\n","[global]\nroi 256\n","roi=256\n","[resource]\nlow=95\nhigh=85\n"}) {
            {std::ofstream f(path,std::ios::binary|std::ios::trunc);f<<invalid;}
            check(!loadRuntimeSettingsIni(path,base,loaded,error),"reject malformed/duplicate/inconsistent config");
            check(loaded.revision==original.revision&&loaded.roi==original.roi,"rejection preserves last valid snapshot");
        }
        {std::ofstream f(path,std::ios::binary|std::ios::trunc);f<<"\xef\xbb\xbf[global]\nroi=256\n";}
        check(loadRuntimeSettingsIni(path,base,loaded,error)&&loaded.roi==256,"accept UTF-8 BOM");
        std::error_code ec;std::filesystem::remove(path,ec);
    }

    std::cout<<"PID/UDP regression tests passed: zero suppression, optional cap, crosshair-relative origin, anti-windup, timestamp lead and live config.\n";
    return 0;
}