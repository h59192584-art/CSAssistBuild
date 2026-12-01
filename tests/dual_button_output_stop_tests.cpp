#include "../src/dual_button_output_stop.h"
#include <iostream>
int main(){
    DualButtonOutputStop disabled(false);
    if(disabled.observe(true,true)||disabled.stopped())return 1;
    DualButtonOutputStop enabled;
    if(enabled.observe(false,false)||enabled.observe(true,false)||enabled.observe(false,true))return 2;
    if(!enabled.observe(true,true)||!enabled.stopped())return 3;
    if(!enabled.observe(true,false)||!enabled.observe(false,true)||!enabled.observe(false,false))return 4;
    DualButtonOutputStop fresh;
    if(fresh.stopped()||fresh.observe(false,false))return 5;
    std::cout<<"Manual XY safety stop state tests passed\n";
    return 0;
}
