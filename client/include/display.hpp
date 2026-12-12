#pragma once
#include "device.hpp"
#include <ft2build.h>
#include FT_FREETYPE_H

namespace sv {
constexpr u32 color(u32 rgb) {return 0xff000000 | (rgb&255)<<16 | (rgb&0xff00) | (rgb>>16);}
constexpr u32 white=color(0xf5f8ff),accent=color(0x65f2cf),grey=color(0xacbace),dark=color(0x091320),
              panel=color(0x182738),pale=color(0x223649),danger=color(0xffba8c),ink=color(0x07372d);

struct Picture {
    int w=0,h=0;
    std::vector<u32> pixels;
    void load(const string&);
};
class Display {
    struct Glyph {
        int left=0,top=0,w=0,h=0,advance=0;
        Bytes bits;
    };
    std::map<std::pair<unsigned int,int>,Glyph> glyphs;
    Framebuffer fb{};
    FT_Library engine=nullptr;
    std::vector<FT_Face> faces;
    u32* data=nullptr;
    u32 stride=0;
    int clipLeft=0,clipRight=1280;
    std::vector<u32> previousArt,nextArt;
    string backdropId;
    Count fadeStart=0;
    unsigned opacity=256;
    const Glyph& glyph(unsigned int,int);
public:
    Display();
    ~Display();
    void start();
    void end();
    void clip(int left=0,int right=1280) {clipLeft=left;clipRight=right;}
    void outline(int x,int y,int w,int h,u32 shade);
    void backdrop(const string& id,const Picture&,Count now);
    bool fading() const {return opacity<256;}
    void resetBackdrop() {backdropId.clear();opacity=256;}
    void box(int x,int y,int w,int h,u32 shade,int radius=10);
    void text(int x,int y,int size,const string&,u32 shade=white,int maxw=1200,int lines=1);
    void gameTitle(const string&);
    void image(int x,int y,int w,int h,const Picture&,bool hero=false,int radius=10);
    void bar(int x,int y,int w,Count value,Count total);
    void button(int x,int y,int w,const string&,bool active);
};
}
