#include "../src/physical_mouse_lock.h"
#include <cstdlib>
#include <iostream>
static void check(bool ok){if(!ok){std::cerr<<"physical mouse lock test failed\n";std::exit(1);}}
int main(){
    PhysicalMouseLockChord chord;
    PhysicalMouseLockConfig c;
    check(!chord.update(c,true,true,false));
    c.enabled=true;
    check(!chord.update(c,true,true,false)); // no activation while already held
    check(!chord.update(c,false,false,false));
    check(!chord.update(c,true,false,false));
    check(chord.update(c,true,true,false));
    check(!chord.update(c,true,false,false));
    check(chord.update(c,true,true,false));
    check(!chord.update(c,true,true,true));
    check(!chord.update(c,true,true,false));
    check(!chord.update(c,false,false,false));
    check(chord.update(c,true,true,false));
    c.key1=physicalLockKey("mouse-x1");c.key2=physicalLockKey("mouse-x2");
    check(!chord.update(c,true,true,false));
    check(!chord.update(c,false,false,false));
    check(chord.update(c,true,true,false));
    c.enabled=false;check(!chord.update(c,true,true,false));
    c.enabled=true;c.key1=c.key2;check(!chord.update(c,false,false,false));check(!chord.update(c,true,true,false));
    check(physicalLockKey("key-f9")==0x78&&physicalLockKey("key-a")==65);
    check(physicalLockKey("key-f5")==0&&physicalLockKey("key-escape")==0&&physicalLockKey("mouse-x3")==0);
    std::cout<<"physical mouse lock tests passed\n";
}
