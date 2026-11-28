#pragma once
#include <algorithm>
#include <cmath>

// Scalar constant-velocity observer. Units: position px, velocity px/s, dt s.
// Independent from actuator commands: no assumption that mouse counts are pixels.
struct RobustCvAxis {
    double position=0, velocity=0, p00=4, p01=0, p11=1e6;
    double lastMeasured=0, lastDelta=0, lastDt=0;
    int residualSign=0, abnormalCount=0, samples=0;
    void reset(double z) { *this=RobustCvAxis{};position=lastMeasured=z; }
    void update(double z,double dt,double alpha,double speedLimit) {
        if(!(dt>0)||!std::isfinite(z))return;
        constexpr double r=2.25;
        const double tau=std::clamp(-0.010/std::log1p(-std::clamp(alpha,0.01,0.999)),0.012,0.120);
        const double q=3*r/(tau*tau*tau);
        const double predicted=position+dt*velocity;
        double a=p00+2*dt*p01+dt*dt*p11+q*dt*dt*dt/3;
        double b=p01+dt*p11+q*dt*dt/2;
        double c=p11+q*dt;
        const double residual=z-predicted;
        const double standard=std::abs(residual)/std::sqrt(std::max(1e-12,a+r));
        const int sign=residual>=0?1:-1;
        if(standard>3) { abnormalCount=residualSign==sign?std::min(3,abnormalCount+1):1;residualSign=sign; }
        else { abnormalCount=0;residualSign=0; }
        const double weight=abnormalCount>=2?1.0:std::clamp(3/std::max(1e-12,standard),0.001,1.0);
        if(abnormalCount>=2) {
            const double extra=15*q;
            a+=extra*dt*dt*dt/3;b+=extra*dt*dt/2;c+=extra*dt;
        }
        const double rr=r/(weight*weight), k0=a/(a+rr), k1=b/(a+rr);
        position=predicted+k0*residual;
        velocity=std::clamp(velocity+k1*residual,-speedLimit,speedLimit);
        p00=std::max(1e-12,(1-k0)*(1-k0)*a+k0*k0*rr);
        p01=(1-k0)*(b-k1*a)+k0*k1*rr;
        p11=std::max(1e-12,c-2*k1*b+k1*k1*(a+rr));
        const double delta=z-lastMeasured, observed=delta/dt;
        const bool consistent=lastDt>0&&delta*lastDelta>0&&std::abs(delta)<=speedLimit*dt&&std::abs(lastDelta)<=speedLimit*lastDt;
        if(consistent&&velocity*observed<0&&std::abs(observed)>120&&std::abs(velocity)>120&&std::abs(residual)>4.5&&weight>0.6) {
            velocity=observed;position=z;
        }
        lastMeasured=z;lastDelta=delta;lastDt=dt;++samples;
    }
};
