#pragma once
#include <string>
#include <string_view>

// Windows virtual-key values, independent of Windows headers for portable tests.
inline int physicalLockKey(std::string_view s) {
    if(s=="mouse-left")return 0x01;
    if(s=="mouse-right")return 0x02;
    if(s=="mouse-middle")return 0x04;
    if(s=="mouse-x1")return 0x05;
    if(s=="mouse-x2")return 0x06;
    if(s=="key-ctrl")return 0x11;
    if(s=="key-shift")return 0x10;
    if(s=="key-alt")return 0x12;
    if(s=="key-space")return 0x20;
    if(s=="key-tab")return 0x09;
    if(s=="key-enter")return 0x0D;
    if(s.size()==5&&s.substr(0,4)=="key-"){
        const char c=s[4];
        if(c>='a'&&c<='z')return c-'a'+'A';
        if(c>='0'&&c<='9')return c;
    }
    if(s.substr(0,5)=="key-f"){
        for(int f=1;f<=12;++f)
            if(f!=5&&f!=6&&s==std::string("key-f")+std::to_string(f))return 0x6F+f;
    }
    return 0;
}
struct PhysicalMouseLockConfig {
    bool enabled=false;
    int key1=0x78,key2=0x79; // F9 + F10
    bool operator==(const PhysicalMouseLockConfig&)const=default;
};
class PhysicalMouseLockChord {
    PhysicalMouseLockConfig config_{};
    bool armed_=false;
public:
    // After enabling, remapping or ESC, require both keys released before
    // accepting another chord. Otherwise either release immediately unlocks.
    bool update(const PhysicalMouseLockConfig& c,bool a,bool b,bool escape) {
        if(c!=config_){config_=c;armed_=false;}
        if(!c.enabled||c.key1==0||c.key2==0||c.key1==c.key2||escape){
            armed_=false;return false;
        }
        if(!armed_){if(!a&&!b)armed_=true;return false;}
        return a&&b;
    }
};
