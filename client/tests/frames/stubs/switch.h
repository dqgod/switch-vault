#pragma once
// 仅为内存中的绘图与输入提供类型。无设备、文件系统或网络实现。
#include <cstdint>
#include <stdexcept>
using u8=std::uint8_t;
using u32=std::uint32_t;
using u64=std::uint64_t;
using Result=u32;
struct Thread {};
struct AccountUid {};
struct FsSaveDataInfo {u64 save_data_id=1;};
constexpr int AppletType_Application=1,CUR_PROCESS_HANDLE=1;
inline u64 frontProcess=1;
inline int appletGetAppletType(){return AppletType_Application;}
inline Result pmdmntInitialize(){return 0;}
inline void pmdmntExit(){}
inline Result pmdmntGetApplicationProcessId(u64* pid){*pid=frontProcess;return 0;}
inline Result svcGetProcessId(u64* pid,int){*pid=1;return 0;}
struct PadState {};
struct Framebuffer {};
inline u64 testFrameTime=10000;
inline u32 framebufferPixels[1280*720];
inline int testFocus=1;
inline int appletGetFocusState() {return testFocus;}
constexpr int AppletFocusState_InFocus=1;
inline bool sleepDisabled=false;
inline int pulses=0;
struct AppletSleep {
    bool get(bool& disabled) const {disabled=sleepDisabled;return true;}
    bool set(bool disabled) const {sleepDisabled=disabled;return true;}
    bool pulse() const {++pulses;return true;}
};
enum : u64 {
    HidNpadButton_A=1, HidNpadButton_B=2, HidNpadButton_X=4, HidNpadButton_Y=8,
    HidNpadButton_AnyLeft=16, HidNpadButton_AnyRight=32,
    HidNpadButton_AnyUp=64, HidNpadButton_AnyDown=128,
    HidNpadButton_L=256, HidNpadButton_R=512, HidNpadButton_ZL=1024, HidNpadButton_ZR=2048,
    HidNpadButton_Minus=4096, HidNpadButton_Plus=8192
};
inline bool R_SUCCEEDED(Result result){return result==0;}
inline void* nwindowGetDefault(){return nullptr;}
constexpr int PIXEL_FORMAT_RGBA_8888=0;
inline Result framebufferCreate(Framebuffer*,void*,int w,int h,int,int){return w!=1280 || h!=720;}
inline Result framebufferMakeLinear(Framebuffer*){return 0;}
inline void framebufferClose(Framebuffer*){}
inline u32* framebufferBegin(Framebuffer*,u32* pitch){*pitch=1280*sizeof(u32);return framebufferPixels;}
inline void framebufferEnd(Framebuffer*){}

enum { PlServiceType_User, PlSharedFontType_ChineseSimplified,
       PlSharedFontType_Standard, PlSharedFontType_ExtChineseSimplified };
struct PlFontData {void* address;unsigned size;};
inline Result plInitialize(int){return 0;}
inline void plExit(){}
inline Result plGetSharedFontByType(PlFontData*,int kind){return kind!=PlSharedFontType_ChineseSimplified;}
// 只对夹具中的 UTF-8 字符计数。字形桩按码点前进，不读取系统字体。
inline int decode_utf8(u32* cp,const u8* p){
    const int n=*p<0x80 ? 1 : *p<0xe0 ? 2 : *p<0xf0 ? 3 : 4;
    *cp=n==1 ? *p : (*p & ((1u<<(7-n))-1));
    for(int i=1;i<n;i++) {
        if((p[i]&0xc0)!=0x80) return -1;
        *cp=(*cp<<6)|(p[i]&63);
    }
    return n;
}
