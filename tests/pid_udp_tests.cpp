#include <iostream>
#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include "../src/pid_udp.h"
#include "../src/roi_coordinates.h"
#include "../src/runtime_config.h"
#include "../src/trajectory_puzzle.h"
#include "../src/motion_fusion.h"

static void check(bool ok,const char* message) {
    if(!ok) {
        std::cerr<<"FAILED: "<<message<<"\n";
        std::exit(10);
    }
}

int main() {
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

    // V1.43: serial dispatch timing is included in the prediction horizon.
    {
        PidSettings cfg;
        cfg.velocityAlpha=1.0;cfg.latencyCompMs=8.0;cfg.maxPredictionMs=35.0;
        cfg.maxLeadPx=64.0;
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        predictor.update(0.0,0.0,t0,10.0,0,cfg,0.0);
        const auto point=predictor.update(5.0,0.0,t0+std::chrono::milliseconds(10),
            10.0,0,cfg,4.0);
        check(std::abs(point.first-16.0)<1e-6,
              "dispatch EMA should extend the lead horizon by its measured 4 ms");
        check(std::abs(predictor.lastHorizonMs()-22.0)<1e-6,
              "prediction horizon should include frame age, configured latency and dispatch EMA");
        check(std::abs(predictor.outputLatencyMs()-4.0)<1e-6,
              "dispatch latency diagnostic should report the supplied software timing");
    }

    // V1.43.1: capture age and output delay are independently budgeted under
    // one maximum horizon, so a configured reserve cannot be counted twice.
    {
        PidSettings cfg;
        cfg.velocityAlpha=1.0;cfg.latencyCompMs=8.0;cfg.maxPredictionMs=15.0;
        cfg.maxLeadPx=64.0;
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        predictor.update(0.0,0.0,t0,0.0,0,cfg,0.0);
        const auto point=predictor.update(5.0,0.0,t0+std::chrono::milliseconds(10),
            10.0,0,cfg,4.0);
        check(std::abs(predictor.lastFrameAgeHorizonMs()-10.0)<1e-6,
              "capture age must be reported independently");
        check(std::abs(predictor.lastOutputDelayHorizonMs()-5.0)<1e-6,
              "output delay must consume only the remaining horizon budget");
        check(std::abs(predictor.lastHorizonMs()-15.0)<1e-6,
              "combined horizon must not exceed the configured maximum");
        check(std::abs(point.first-12.5)<1e-6,
              "lead must use the capped 15 ms combined horizon exactly once");
    }

    // V1.43.1: a credible measured direction reversal updates the observer
    // immediately rather than carrying the previous velocity through several frames.
    {
        PidSettings cfg;
        cfg.velocityAlpha=1.0;cfg.latencyCompMs=0.0;cfg.maxPredictionMs=35.0;
        cfg.maxLeadPx=64.0;
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        predictor.update(0.0,0.0,t0,0.0,0,cfg);
        predictor.update(5.0,0.0,t0+std::chrono::milliseconds(10),0.0,0,cfg);
        const auto reversed=predictor.update(0.0,0.0,
            t0+std::chrono::milliseconds(20),10.0,0,cfg);
        const auto state=predictor.controlState();
        check(state.reversingX&&state.confidence>=0.25,
              "trusted target reversal must be exposed to the PID motion context");
        check(predictor.velocityX()<0.0&&reversed.first<0.0,
              "observer velocity and predicted lead must change direction promptly");
        check(std::abs(reversed.first+2.5)<1e-6,
              "first prediction after a trusted reversal must be damped on the reversing axis");
    }

    // V1.47.5: the new default lead budget avoids the old 12 px saturation
    // during fast, sustained motion while remaining bounded at 32 px.
    {
        PidSettings cfg;
        cfg.velocityAlpha=1.0;cfg.latencyCompMs=35.0;cfg.maxPredictionMs=35.0;
        cfg.maxTargetSpeed=2500.0;
        check(std::abs(cfg.maxLeadPx-32.0)<1e-9,
              "default lead budget should be 32 px");
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        predictor.update(0.0,0.0,t0,0.0,0,cfg);
        const auto point=predictor.update(25.0,0.0,
            t0+std::chrono::milliseconds(10),0.0,0,cfg);
        check(std::abs((point.first-25.0)-32.0)<1e-6,
              "fast-motion lead should use the 32 px default cap, not 12 px");
    }

    // V1.47.5: one or two missed observations keep the trusted velocity;
    // an extended gap expires it before a different target can inherit it.
    {
        PidSettings cfg;
        cfg.velocityAlpha=1.0;cfg.latencyCompMs=0.0;cfg.maxPredictionMs=35.0;
        cfg.maxLeadPx=0.0;
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        predictor.update(0.0,0.0,t0,0.0,0,cfg);
        predictor.update(5.0,0.0,t0+std::chrono::milliseconds(10),0.0,0,cfg);
        check(std::abs(predictor.velocityX()-500.0)<1e-6,
              "initial trusted velocity should be 500 px/s");
        check(!predictor.expireIfStale(t0+std::chrono::milliseconds(30),50.0),
              "brief no-target interval must retain the track");
        check(std::abs(predictor.velocityX()-500.0)<1e-6,
              "brief no-target interval must preserve velocity");
        const auto reacquired=predictor.update(15.0,0.0,
            t0+std::chrono::milliseconds(30),0.0,0,cfg);
        check(std::abs(predictor.velocityX()-500.0)<1e-6&&
              std::abs(reacquired.first-15.0)<1e-6,
              "reacquisition after a short gap must preserve the continuous-motion estimate");
        check(predictor.expireIfStale(t0+std::chrono::milliseconds(90),50.0),
              "track must expire after the configured short-gap window");
        check(std::abs(predictor.velocityX())<1e-9,
              "expired track must not leak stale velocity into a new target");
    }

    // V1.43: one isolated detector jump must not inject a false velocity reversal.
    {
        PidSettings cfg;
        cfg.velocityAlpha=0.35;cfg.latencyCompMs=8.0;cfg.maxPredictionMs=35.0;
        cfg.maxLeadPx=12.0;cfg.maxTargetSpeed=2500.0;
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        predictor.update(100.0,100.0,t0,10.0,0,cfg);
        predictor.update(105.0,100.0,t0+std::chrono::milliseconds(10),10.0,0,cfg);
        const auto spike=predictor.update(140.0,100.0,
            t0+std::chrono::milliseconds(20),10.0,0,cfg);
        check(predictor.robustWeight()==0.0,
              "implausible single-frame innovation should be rejected");
        check(predictor.velocityX()>0.0&&predictor.velocityX()<250.0,
              "rejected observation must not reverse or inflate the velocity estimate");
        check(spike.first<120.0,
              "single-frame outlier must not pull the predicted aim point to the outlier");
        predictor.update(115.0,100.0,t0+std::chrono::milliseconds(30),10.0,0,cfg);
        check(predictor.velocityX()>0.0&&predictor.velocityX()<600.0,
              "observer should recover from an isolated outlier on the next valid frame");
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
        check(old<0.0&&fresh<0.0,
              "default output reversal brake and optional full-state guard both remove stale-direction output");
        check(legacy.reversalCount()>0,
              "default reversal brake must record an output-direction transition");
        guarded.reset();
        check(guarded.update(0.0,0.01,0.5,0.0,0.0,cfg)==0.0,"reset and zero error suppress motion");
    }

    // V1.43.1: predictor motion context raises PID response during a maneuver,
    // while calm motion retains the existing time-normalized smoothing baseline.
    {
        PidSettings cfg;cfg.deadzone=0.0;cfg.smooth=0.2;
        BoundedPidAxis calm,adaptive;
        for(int i=0;i<30;++i) {
            calm.update(20.0,0.01,0.5,0.0,0.0,cfg);
            adaptive.update(20.0,0.01,0.5,0.0,0.0,cfg,600.0,0.0,1.0,false);
        }
        const double calmOutput=calm.update(10.0,0.01,0.5,0.0,0.0,cfg);
        const double adaptiveOutput=adaptive.update(
            10.0,0.01,0.5,0.0,0.0,cfg,-600.0,-50000.0,1.0,true);
        check(std::abs(adaptiveOutput-5.0)<std::abs(calmOutput-5.0),
              "motion-aware PID smoothing must follow the new command faster during a reversal");
        check(adaptive.lastAdaptiveAlpha()>calm.lastAdaptiveAlpha(),
              "adaptive alpha must increase with confident motion/reversal context");
    }

    // V1.47.6: stable same-direction pursuit gets a response floor even
    // without a reversal event; this addresses the low alpha seen in the 64 px run.
    {
        PidSettings cfg;cfg.deadzone=0.0;cfg.smooth=0.45;
        cfg.derivativeFilterMs=8.0;cfg.directionBrake=false;
        BoundedPidAxis stable;
        stable.update(40.0,0.01,0.52,0.81,0.011,cfg,1800.0,0.0,1.0,false);
        check(stable.lastStableTracking(),
              "high-confidence non-reversing high-speed motion should enter stable tracking mode");
        check(stable.lastAdaptiveAlpha()>=0.75,
              "stable tracking response alpha must have a 0.75 floor");

        // A large negative derivative may damp a positive P+I command, but
        // stable tracking must not allow it to reverse that command.
        BoundedPidAxis damping;
        damping.update(20.0,0.01,0.52,0.81,0.011,cfg,1800.0,0.0,1.0,false);
        const double second=damping.update(10.0,0.01,0.52,0.81,0.011,cfg,
                                           1800.0,0.0,1.0,false);
        const double base=0.52*10.0+0.81*0.30;
        check(damping.lastDTermLimited(),
              "opposing derivative must be limited during stable high-speed pursuit");
        check(std::abs(damping.lastEffectiveDTerm()+0.50*base)<1e-6,
              "opposing derivative must be bounded to half of the P+I command");
        check(second>0.0,
              "derivative damping must not reverse the stable tracking command");
    }

    // V1.47.7: forecast changes must not enter the feedback derivative or integral.
    {
        PidSettings cfg;cfg.deadzone=0;cfg.smooth=1;cfg.derivativeFilterMs=8;
        BoundedPidAxis axis;
        axis.update(10,0.01,0,0,0.01,cfg,0,0,0,false,10,true);
        axis.update(30,0.01,0,0,0.01,cfg,0,0,0,false,10,true);
        check(std::abs(axis.lastEffectiveDTerm())<1e-12,"lead changes must not enter feedback derivative");
        axis.update(30,0.01,0,0,0.01,cfg,0,0,0,false,8,true);
        check(axis.lastEffectiveDTerm()<0,"real feedback motion retains derivative braking");
        axis.update(30,0.01,0,0,0.01,cfg,0,0,0,false,999,false);
        check(std::abs(axis.lastEffectiveDTerm())<2,"rejected measurement must not create derivative kick");
    }
    {
        PidSettings cfg;cfg.deadzone=0;cfg.smooth=1;
        BoundedPidAxis axis;
        axis.update(30,.01,.5,1,.01,cfg,0,0,0,false,10,true,.01);
        const auto v=axis.update(10,.01,.5,1,.01,cfg,0,0,0,false,10,true,.01);
        check(std::abs(v-5.2)<1e-9,"integral is based on measured feedback only");
        TargetMotionPredictor p;auto t=std::chrono::steady_clock::time_point{};
        p.update(0,0,t,10,0,cfg);p.update(5,0,t+std::chrono::milliseconds(10),10,0,cfg);
        const auto speed=p.velocityX();p.update(999,0,t,10,0,cfg);
        check(std::abs(p.velocityX()-speed)<1e-9,"late frame cannot reset trusted velocity");
    }

    // V1.47.8: independent intentional offset, direction confirmation, and bounded bonus.
    {
        PidSettings cfg;cfg.velocityAlpha=1;cfg.maxLeadPx=64;cfg.latencyCompMs=8;
        cfg.activeLeadEnabled=true;cfg.activeLeadMs=8;cfg.activeLeadMaxPx=6;
        PidSettings baseline=cfg;baseline.activeLeadEnabled=false;
        TargetMotionPredictor a,b;auto t=std::chrono::steady_clock::time_point{};
        for(int i=0;i<=20;++i){
            auto at=t+std::chrono::milliseconds(10*i);
            const auto x=a.update(5.0*i,0,at,10,0,cfg);
            const auto y=b.update(5.0*i,0,at,10,0,baseline);
            check(std::abs((x.first-y.first)-a.activeLeadX())<1e-9,"extra reference is separate from compensation");
            check(std::abs(a.activeLeadY())<1e-9,"stationary axis has no extra reference");
            if(i<3)check(a.activeLeadX()==0,"no active lead before confirmation");
            if(i>=3)check(std::abs(a.activeLeadX()-4)<1e-9,"500 px/s with 8 ms yields 4 px bonus");
        }
        a.update(100,0,t+std::chrono::milliseconds(210),10,0,cfg);
        check(a.activeLeadX()==0,"stop clears bonus immediately");
        for(int i=22;i<=26;++i)a.update(100-5*(i-21),0,t+std::chrono::milliseconds(10*i),10,0,cfg);
        check(a.activeLeadX()<0,"confirmed opposite motion gets opposite bonus");
        a.expireIfStale(t+std::chrono::milliseconds(270),50);
        check(a.activeLeadX()==0,"missing sample clears intentional reference");
        a.update(70,0,t+std::chrono::milliseconds(280),10,0,cfg);
        check(a.activeLeadX()==0,"reacquisition requires confirmation");
    }
    {
        PidSettings cfg;cfg.velocityAlpha=1;cfg.maxLeadPx=64;cfg.activeLeadEnabled=true;
        cfg.activeLeadMs=20;cfg.activeLeadMaxPx=3;
        TargetMotionPredictor a;auto t=std::chrono::steady_clock::time_point{};
        for(int i=0;i<=10;++i)a.update(10*i,0,t+std::chrono::milliseconds(10*i),10,0,cfg);
        check(std::abs(a.activeLeadX()-3)<1e-9,"extra offset obeys independent cap");
        a.update(90,0,t+std::chrono::milliseconds(110),10,0,cfg);
        check(a.activeLeadX()==0,"reversal clears bonus immediately");
        cfg.predictionEnabled=false;
        a.update(80,0,t+std::chrono::milliseconds(120),10,0,cfg);
        check(a.activeLeadX()==0,"disabled prediction clears bonus");
    }
    {
        PidSettings cfg;cfg.deadzone=0;cfg.smooth=1;
        BoundedPidAxis a;
        for(int i=0;i<100;++i){
            const double out=a.update(1,.01,0,1,.01,cfg,0,0,1,false,-4,true,.01,4);
            check(std::abs(out)<1e-9,"integral does not oppose intentional reference at setpoint");
        }
        a.update(2,.01,0,0,.01,cfg,0,0,1,false,-4,true,.01,5);
        check(std::abs(a.lastEffectiveDTerm())<1e-9,"changing bonus does not kick D");
    }

    // V1.47.9: direct native coordinate mapping and independent profiles.
    {
        for(int roi:{256,320,416})for(int model:{256,320,416}){
            check(std::abs(modelCoordinateToRoi(model*.5f,1,model,roi)-roi*.5f)<1e-5,
                "native center from model pixels");
            check(std::abs(modelCoordinateToRoi(.25f,static_cast<float>(model),model,roi)-roi*.25f)<1e-5,
                "native coordinate from normalized model output");
            check(std::abs(modelCoordinateToRoi(static_cast<float>(model),1,model,roi)-roi)<1e-5,
                "native box extent");
        }
        PidSettings cfg;
        cfg.roiLeadProfiles[0]={10,4,16,1500};
        cfg.roiLeadProfiles[1]={20,8,32,2000};
        cfg.roiLeadProfiles[2]={30,12,64,3000};
        check(nativeRoiSettings(cfg,256,256).activeLeadMaxPx==16&&
              nativeRoiSettings(cfg,320,320).activeLeadMaxPx==32&&
              nativeRoiSettings(cfg,416,416).activeLeadMaxPx==64,"separate ROI profiles");
        check(nativeRoiSettings(cfg,320,320).maxLeadPx==20&&nativeRoiSettings(cfg,416,416).maxTargetSpeed==3000,
              "native prediction profile selects all four fields");
        check(nativeRoiSettings(cfg,512,512).activeLeadMaxPx==24&&nativeRoiProfileIndex(256,320)==-1,
              "other geometry inherits common settings");
        for(int roi:{256,320,416}){
            PidSettings s; s.velocityAlpha=1;s.maxTargetSpeed=2500;s.activeLeadMs=20;s.activeLeadMaxPx=64;
            TargetMotionPredictor a;auto t=std::chrono::steady_clock::time_point{};
            for(int i=0;i<=5;++i)a.update(roi*.25+20*i,roi*.5,t+std::chrono::milliseconds(10*i),10,0,s);
            check(std::abs(a.activeLeadX()-40.0)<1e-9,"same native speed has same 40 px offset across ROI sizes");
            a.reset();
            a.update(roi*.5,roi*.5,t+std::chrono::milliseconds(100),10,0,s);
            check(a.activeLeadX()==0&&a.velocityX()==0,"geometry reset clears prediction history");
        }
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
             <<"[crosshair]\nmode=1\nsample_hotkey=CTRL+F8\nsearch_radius=42\nmin_pixels=5\nh_min=170\nh_max=10\ns_min=140\ns_max=255\nv_min=100\nv_max=255\nrgb_r=10\nrgb_g=220\nrgb_b=20\nrgb_tolerance=32\n"
             <<"[pid]\nkp_x=0.4\nprediction_enabled=1\nlatency_comp_ms=6\nroi256_active_lead_max_px=16\nroi320_active_lead_max_px=32\nroi416_active_lead_max_px=64\n"
             <<"[classes]\nclass2_enabled=1\nclass2_priority=3\nclass2_x=0.45\nclass2_y=0.6\nclass2_confidence=0.25\nclass2_hotkey=CTRL+F2\nclass3_hotkey=SHIFT+F3\n";
        }
        RuntimeSettingsFile base,loaded;std::string error;
        check(loadRuntimeSettingsIni(path,base,loaded,error),"valid runtime INI should load");
        check(loaded.revision==42,"Config revision should load");
        check(nativeRoiSettings(loaded.pid,256,256).activeLeadMaxPx==16&&nativeRoiSettings(loaded.pid,320,320).activeLeadMaxPx==32&&nativeRoiSettings(loaded.pid,416,416).activeLeadMaxPx==64,"ROI caps load independently");
        check(loaded.roi==320&&loaded.crosshairEnabled,"ROI and crosshair live settings should load");
        check(loaded.idleInferenceFps==12&&loaded.activeInferenceFps==60,
              "idle/active inference FPS caps should load");
        check(loaded.crosshairSampleHotkey.virtualKey==0x77&&loaded.crosshairSampleHotkey.modifiers==1,
              "custom crosshair sample hotkey should load from runtime INI");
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
        check(loaded.classHotkeys[2].virtualKey==0x71&&loaded.classHotkeys[2].modifiers==1&&
              loaded.classHotkeys[3].virtualKey==0x72&&loaded.classHotkeys[3].modifiers==2,
              "per-class Ctrl/Shift hotkey bindings should load");
        RuntimeSettingsFile deviceHotkeyBase=base;
        deviceHotkeyBase.deviceOutputHotkey={0x77,0}; // device key-f8
        RuntimeSettingsFile deviceHotkeyResult;std::string deviceHotkeyError;
        check(!loadRuntimeSettingsIni(path,deviceHotkeyBase,deviceHotkeyResult,deviceHotkeyError),
              "crosshair sample hotkey must not reuse the device-output main key, even with different modifiers");
        const auto original=loaded;
        for(const char* invalid:{"[pid]\nroi320_active_lead_max_px=65\n","[global]\nroi=256\nroi=320\n","[global]\nroi 256\n","roi=256\n","[resource]\nlow=95\nhigh=85\n","[classes]\nclass0_hotkey=ALT+F4\n","[classes]\nclass0_hotkey=F5\n","[classes]\nclass0_hotkey=CTRL+ALT+DELETE\n","[classes]\nclass0_hotkey=CTRL+F1\nclass1_hotkey=CTRL+F1\n","[crosshair]\nsample_hotkey=CTRL+F1\n[classes]\nclass0_hotkey=CTRL+F1\n"}) {
            {std::ofstream f(path,std::ios::binary|std::ios::trunc);f<<invalid;}
            check(!loadRuntimeSettingsIni(path,base,loaded,error),"reject malformed/duplicate/inconsistent config");
            check(loaded.revision==original.revision&&loaded.roi==original.roi,"rejection preserves last valid snapshot");
        }
        {std::ofstream f(path,std::ios::binary|std::ios::trunc);f<<"\xef\xbb\xbf[global]\nroi=256\n";}
        check(loadRuntimeSettingsIni(path,base,loaded,error)&&loaded.roi==256,"accept UTF-8 BOM");
        std::error_code ec;std::filesystem::remove(path,ec);
    }

    // Deterministic clock: held chord, timing scale, signed fractional
    // displacement, release cancellation, completion and new chord rearm.
    {
        PuzzleTrajectory data;
        data.rate=0.5;data.scaleX=2;data.scaleY=0.5;
        data.points={{0,0.25,1,1},{100,0.25,1,1},{200,-1,2,1}};
        PuzzlePlayback play(data);
        PuzzleStep step;
        check(!play.updateChord(true,true,0),"already-held chord does not trigger");
        check(!play.nextDue(0,step),"no move before a neutral chord");
        play.updateChord(false,true,1);
        check(play.updateChord(true,true,10),"new both-down edge triggers once");
        check(play.nextDue(10,step)&&step.x==1&&step.y==1,"dx positive moves right; dy positive moves down; fractional scale is preserved");
        check(!play.nextDue(209,step),"rate scales absolute timestamps");
        check(play.nextDue(210,step)&&step.x==0&&step.y==0,"fractional residual preserved");
        play.updateChord(false,true,211);
        check(!play.nextDue(1000,step)&&!play.active(),"either release cancels remainder");
        check(play.updateChord(true,true,1200),"fresh chord starts from beginning");
        check(play.nextDue(1200,step)&&step.x==1,"restart resets fraction and positive dx remains right");
        check(play.nextDue(1400,step)&&step.x==0,"second event at scaled time");
        check(play.nextDue(1600,step)&&step.x==-2&&step.y==1,"negative dx moves left while positive dy remains down");
        check(!play.active()&&!play.updateChord(true,true,1700),"completion does not repeat on hold");
        play.updateChord(false,true,1701);
        check(play.updateChord(true,true,1800),"next chord re-arms");
        play.cancel();check(!play.updateChord(true,true,1801)&&!play.active(),"ESC cancellation remains latched");
    }

    // Explicit horizontal sign convention: positive dx is right, negative dx is left.
    // This is a trajectory-only mapping; PID output sign and Y mapping are untouched.
    {
        PuzzleTrajectory data;data.points={{0,5,0,1},{1,-3,0,1},{2,0,4,1},{3,0,-2,1}};
        PuzzlePlayback play(data);PuzzleStep step;
        play.updateChord(false,true,0);
        check(play.updateChord(true,true,1),"direction test chord starts");
        check(play.nextDue(1,step)&&step.x==5&&step.y==0,"dx > 0 maps to positive/right X");
        check(play.nextDue(2,step)&&step.x==-3&&step.y==0,"dx < 0 maps to negative/left X");
        check(play.nextDue(3,step)&&step.x==0&&step.y==4,"dy > 0 remains positive/down Y");
        check(play.nextDue(4,step)&&step.x==0&&step.y==-2,"dy < 0 remains negative/up Y");
    }

    // Balanced fusion preserves separate source dispatch and never
    // collapses opposing PID/trajectory vectors into one zero vector.
    {
        BalancedMotionScheduler scheduler;
        check(scheduler.choose(true,true)==MotionOutputSource::Trajectory,"balanced fusion starts with trajectory");
        check(scheduler.choose(true,true)==MotionOutputSource::Pid,"balanced fusion alternates to PID");
        check(scheduler.choose(true,true)==MotionOutputSource::Trajectory,"balanced fusion alternates back to trajectory");
        check(scheduler.choose(true,false)==MotionOutputSource::Pid,"single pending PID is not delayed");
        check(scheduler.choose(false,true)==MotionOutputSource::Trajectory,"single pending trajectory is not delayed");
    }
    // Runtime snapshot replacement is idle-only and preserves the chord latch.
    {
        PuzzleStep step;
        PuzzleTrajectory original;original.revision=7;original.points={{0,1,0,1}};
        PuzzlePlayback play(original);
        check(!play.updateChord(true,true,0),"held-at-start chord remains unarmed");
        play.updateChord(false,true,1);
        check(play.updateChord(true,true,2),"initial chord starts");
        PuzzleTrajectory replacement;replacement.revision=8;replacement.points={{0,3,0,1}};
        check(!play.replaceData(replacement),"active playback cannot be replaced");
        play.updateChord(false,true,3);
        check(play.replaceData(replacement)&&play.revision()==8&&play.count()==1,"idle playback accepts newest snapshot");
        check(!play.updateChord(false,true,4),"neutral update only rearms");
        check(play.updateChord(true,true,5),"next chord starts updated snapshot");
        check(play.nextDue(5,step)&&step.x==3,"next chord uses updated displacement with positive dx to the right");
    }
    std::cout<<"PID/UDP regression tests passed: zero suppression, anti-windup, robust motion reversal, adaptive PID response, split delay budgeting and live config.\n";
    return 0;
}