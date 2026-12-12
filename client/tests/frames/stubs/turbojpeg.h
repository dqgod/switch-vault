#pragma once
// 仅识别本测试定义的 12 字节标识。根据序号生成不同的纯色 RGBA 封面。
#include <cstring>
constexpr int TJPF_RGBA=4,TJFLAG_FASTDCT=1;
inline int tjInitDecompress(){return 1;}
inline int tjDecompressHeader3(int,const u8* data,std::size_t n,int* w,int* h,int*,int*) {
    if(n!=12 || std::memcmp(data,"test-color:",11) || !data[11]) return 1;
    *w=*h=16;
    return 0;
}
inline int tjDecompress2(int,const u8* data,std::size_t,u8* out,int w,int,int h,int,int) {
    const int id=data[11];
    for(int i=0;i<w*h;i++){
        *out++=u8(19+137*id);
        *out++=u8(71+101*id);
        *out++=u8(29+181*id);
        *out++=255;
    }
    return 0;
}
inline void tjDestroy(int){}
