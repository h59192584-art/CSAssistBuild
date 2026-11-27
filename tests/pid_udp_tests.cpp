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

    // V1.43.2 read-only diagnostics: expose P/I/D decomposition and
    // before/after smoothing without changing the computed control output.
    {
        PidSettings cfg;
        cfg.deadzone=0.0;cfg.smooth=0.5;cfg.derivativeFilterMs=8.0;
        BoundedPidAxis diagnosticAxis;
        const double first=diagnosticAxis.update(10.0,0.01,0.5,0.2,0.011,cfg);
        check(std::abs(diagnosticAxis.lastPterm()-5.0)<1e-9,
              "P-term diagnostic should equal kp times current error");
        check(std::abs(diagnosticAxis.lastIterm()-0.02)<1e-9,
              "I-term diagnostic should report the accepted integral contribution");
        check(std::abs(diagnosticAxis.lastDterm())<1e-9,
              "first sample derivative term should be zero");
        check(std::abs(diagnosticAxis.lastCommanded()-(diagnosticAxis.lastPterm()+diagnosticAxis.lastIterm()+diagnosticAxis.lastDterm()))<1e-9,
              "PID term diagnostics should sum to the pre-smoothing command");
        check(std::abs(diagnosticAxis.lastOutput()-first)<1e-9,
              "post-smoothing diagnostic should equal the returned output");
        const double second=diagnosticAxis.update(12.0,0.01,0.5,0.2,0.011,cfg);
        check(std::abs(diagnosticAxis.lastOutput()-second)<1e-9,
              "second post-smoothing diagnostic should equal returned output");
        check(diagnosticAxis.lastDterm()>0.0,
              "D-term diagnostic should expose the filtered derivative contribution");
        check(std::abs(diagnosticAxis.lastCommanded()-diagnosticAxis.lastOutput())>1e-6,
              "pre-smoothing and post-smoothing diagnostics should distinguish EMA effect");
    }

    // V1.43.2 distinguishes full DirectionBrake, default output reversal brake,
    // and deadzone entry as independent diagnostic events.
    {
        PidSettings cfg;cfg.deadzone=0.0;cfg.smooth=1.0;cfg.directionBrake=true;
        BoundedPidAxis directionBrakeAxis;
        directionBrakeAxis.update(10.0,0.01,0.5,0.0,0.0,cfg);
        directionBrakeAxis.update(-10.0,0.01,0.5,0.0,0.0,cfg);
        check(directionBrakeAxis.directionBrakeTriggered(),
              "error sign change should expose full DirectionBrake activation");
        check(!directionBrakeAxis.outputReversalBrakeTriggered(),
              "full DirectionBrake reset should be distinguishable from output reversal brake");

        cfg.directionBrake=false;
        BoundedPidAxis outputBrake;
        outputBrake.update(10.0,0.01,0.5,0.0,0.0,cfg);
        outputBrake.update(-10.0,0.01,0.5,0.0,0.0,cfg);
        check(!outputBrake.directionBrakeTriggered()&&outputBrake.outputReversalBrakeTriggered(),
              "default output reversal brake should be exposed separately");

        BoundedPidAxis deadzone;
        cfg.deadzone=1.5;
        check(deadzone.update(1.0,0.01,0.5,0.0,0.0,cfg)==0.0&&deadzone.deadzoneTriggered(),
              "deadzone entry should be exposed without producing output");
    }

    // V1.43.2 observer diagnostics expose velocity/lead changes, reinitialization
    // and hard outlier rejection without altering the predicted coordinates.
    {
        PidSettings cfg;cfg.velocityAlpha=1.0;cfg.latencyCompMs=0.0;
        cfg.maxPredictionMs=20.0;cfg.maxLeadPx=64.0;cfg.maxTargetSpeed=2500.0;
        TargetMotionPredictor predictor;
        const auto t0=std::chrono::steady_clock::time_point{};
        const auto first=predictor.update(0.0,0.0,t0,10.0,0,cfg);
        check(predictor.reinitialized()&&std::abs(first.first)<1e-9,
              "first observer sample should be marked as reinitialized");
        const auto second=predictor.update(10.0,0.0,t0+std::chrono::milliseconds(10),10.0,0,cfg);
        check(!predictor.reinitialized()&&!predictor.hardOutlier(),
              "normal observer update should clear event flags");
        check(std::abs(predictor.velocityDeltaX()-1000.0)<1e-6,
              "velocity delta should report the actual accepted velocity change");
        check(std::abs(predictor.leadDeltaX()-10.0)<1e-6,
              "lead delta should report the actual prediction lead change");
        check(std::abs(second.first-20.0)<1e-6,
              "diagnostics must not change the observer predicted coordinate");
        const auto third=predictor.update(20.0,0.0,t0+std::chrono::milliseconds(20),10.0,0,cfg);
        check(std::abs(predictor.velocityDeltaX())<1e-6&&
              std::abs(predictor.leadDeltaX())<1e-6,
              "steady motion should report zero velocity and lead deltas");
        (void)third;
        predictor.update(70.0,0.0,t0+std::chrono::milliseconds(30),10.0,0,cfg);
        check(predictor.hardOutlier()&&!predictor.reinitialized(),
              "large innovation below the jump reset bound should be marked as a hard outlier");
        check(std::abs(predictor.velocityDeltaX())<1e-6,
              "rejected hard outlier must not change trusted velocity");
        const double priorVelocity=predictor.velocityX();
        predictor.update(30.0,0.0,t0+std::chrono::milliseconds(40),10.0,1,cfg);
        check(predictor.reinitialized(),
              "target class change should be marked as observer reinitialization");
        check(std::abs(predictor.velocityDeltaX()+priorVelocity)<1e-6,
              "reinitialization delta should expose the discarded prior velocity");
        check(std::abs(predictor.leadDeltaX()+10.0)<1e-6,
              "reinitialization delta should expose the discarded prior lead");
    }

    std::cout<<"PID/UDP regression tests passed: zero suppression, PID decomposition diagnostics, brake/deadzone events, predictor deltas, robust reversal, split delay budgeting and live config.\n";
    return 0;
}