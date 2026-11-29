#include "PredictiveController.h"
#include <iostream>
#include <iomanip>
#include <cmath>
int main(){std::cout<<std::setprecision(17);for(int k=0;k<4;++k){PredictiveController c;c.SetGainRate(1);c.SetFeedforwardX(k%2==0);c.SetFeedforwardY(k%2==1);for(int i=0;i<1000;++i){const auto t=100000+10000*i;const auto a=c.Update(20*std::sin(i*.02+k),10*std::cos(i*.03),t,.01);std::cout<<a.dx<<' '<<a.dy<<'\n';}}}
