#include "display.hpp"
#include <cmath>
#include <turbojpeg.h>
#include <png.h>

namespace sv {
static inline u32 mix(u32 dst,u32 src,unsigned opacity) {
    const unsigned t=256-opacity;
    return 0xff000000 | ((((src&0xff00ff)*opacity+(dst&0xff00ff)*t)>>8)&0xff00ff)
        | ((((src&0xff00)*opacity+(dst&0xff00)*t)>>8)&0xff00);
}
void Picture::load(const string& bytes) {
    pixels.clear(); w=h=0;
    if (bytes.size()<12) return;
    auto* source=reinterpret_cast<const unsigned char*>(bytes.data());
    if (source[0]==0x89 && !png_sig_cmp(source,0,8)) {
        png_image image{};
        image.version=PNG_IMAGE_VERSION;
        if (png_image_begin_read_from_memory(&image,source,bytes.size())) {
            if (image.width<=1280 && image.height<=1280) {
                image.format=PNG_FORMAT_RGBA;
                pixels.resize(image.width*image.height);
                if (png_image_finish_read(&image,nullptr,pixels.data(),0,nullptr)) {
                    w=image.width;h=image.height;
                } else pixels.clear();
            }
        }
        png_image_free(&image);
        return;
    }
    auto decoder=tjInitDecompress();
    if (!decoder) return;
    int sub=0,mode=0;
    if (tjDecompressHeader3(decoder,source,bytes.size(),&w,&h,&sub,&mode)==0 &&
        w>0 && h>0 && w<=1280 && h<=1280) {
        pixels.resize(w*h);
        if (tjDecompress2(decoder,source,bytes.size(),reinterpret_cast<unsigned char*>(pixels.data()),
                          w,0,h,TJPF_RGBA,TJFLAG_FASTDCT)) pixels.clear();
    }
    tjDestroy(decoder);
}
Display::Display() {
    check(plInitialize(PlServiceType_User),"无法打开系统字体");
    require(FT_Init_FreeType(&engine)==0,"字体引擎不可用");
    for (auto kind:{PlSharedFontType_ChineseSimplified,PlSharedFontType_Standard,PlSharedFontType_ExtChineseSimplified}) {
        PlFontData font{};
        FT_Face face=nullptr;
        if (R_SUCCEEDED(plGetSharedFontByType(&font,kind)) &&
            !FT_New_Memory_Face(engine,static_cast<FT_Byte*>(font.address),font.size,0,&face))
            faces.push_back(face);
    }
    require(!faces.empty(),"系统字体不可用");
    check(framebufferCreate(&fb,nwindowGetDefault(),1280,720,PIXEL_FORMAT_RGBA_8888,2),"屏幕初始化失败");
    check(framebufferMakeLinear(&fb),"屏幕缓冲区错误");
}
Display::~Display() {
    framebufferClose(&fb);
    for (auto face:faces) FT_Done_Face(face);
    FT_Done_FreeType(engine);
    plExit();
}
void Display::start() {
    clip();
    if (glyphs.size()>1200) glyphs.clear();
    data=static_cast<u32*>(framebufferBegin(&fb,&stride));
    stride/=4;
    for (int y=0;y<720;y++) std::fill_n(data+y*stride,1280,mix(dark,pale,(720-y)/8));
}
void Display::end() { framebufferEnd(&fb); }
const Display::Glyph& Display::glyph(unsigned int code,int size) {
    auto [it,fresh]=glyphs.try_emplace({code,size});
    auto& g=it->second;
    if (!fresh) return g;
    g.advance=size;
    for (auto face:faces) {
        FT_UInt index=FT_Get_Char_Index(face,code);
        if (!index || FT_Set_Pixel_Sizes(face,0,size) || FT_Load_Glyph(face,index,FT_LOAD_RENDER)) continue;
        auto slot=face->glyph;
        g.advance=slot->advance.x>>6;
        g.left=slot->bitmap_left;
        g.top=slot->bitmap_top;
        g.w=slot->bitmap.width;g.h=slot->bitmap.rows;
        g.bits.resize(g.w*g.h);
        for (int i=0;i<g.h;i++)
            std::memcpy(g.bits.data()+i*g.w,slot->bitmap.buffer+i*slot->bitmap.pitch,g.w);
        break;
    }
    return g;
}
void Display::gameTitle(const string& name) {
    // 按实际字体宽度缩小长标题，始终保留下一行的游戏标识和版本。
    for (int size : {54,46,39,33}) {
        int width=0;
        auto* s=reinterpret_cast<const uint8_t*>(name.c_str());
        while (*s && width<=1000) {
            uint32_t cp=0;
            int n=decode_utf8(&cp,s);
            if (n<=0) break;
            s+=n;
            width+=glyph(cp,size).advance;
        }
        if (width<=1000) {
            text(55,173+(54-size)/2,size,name,white,1000);
            return;
        }
    }
    text(55,166,29,name,white,1000,2);
}
void Display::text(int x,int y,int size,const string& text,u32 shade,int maxw,int lines) {
    int cursor=x;
    const auto* s=reinterpret_cast<const uint8_t*>(text.c_str());
    while (*s) {
        uint32_t cp=0;
        int n=decode_utf8(&cp,s);
        if (n<=0) break;
        s+=n;
        auto& g=glyph(cp,size);
        if (cursor+g.advance>x+maxw || cp=='\n') {
            if (--lines<=0) break;
            cursor=x;
            y+=size+9;
            if (cp=='\n') continue;
        }
        for (int j=0;j<g.h;j++) {
            int yy=y+size-g.top+j;
            if (yy<0 || yy>=720) continue;
            for (int i=0;i<g.w;i++) {
                int xx=cursor+g.left+i;
                if (xx<clipLeft || xx>=clipRight) continue;
                auto& pixel=data[yy*stride+xx];
                pixel=mix(pixel,shade,g.bits[j*g.w+i]);
            }
        }
        cursor+=g.advance;
    }
}
static int inset(int y,int h,int r) {
    int v=r-std::min(y,h-1-y);
    return v<=0?0:r-static_cast<int>(std::sqrt(r*r-v*v));
}
void Display::box(int x,int y,int w,int h,u32 shade,int radius) {
    radius=std::min({radius,w/2,h/2});
    for (int j=0;j<h;j++) {
        if (j+y<0 || j+y>=720) continue;
        int pad=inset(j,h,radius);
        int left=std::max(clipLeft,x+pad),right=std::min(clipRight,x+w-pad);
        if (left<right) std::fill_n(data+(j+y)*stride+left,right-left,shade);
    }
}
void Display::outline(int x,int y,int w,int h,u32 shade) {
    // 空心描边可独立穿过两张静止的封面，不会用实色遮住图片。
    for (int j=0;j<h;j++) {
        int outer=inset(j,h,15);
        int inner=(j<5 || j>=h-5)?w/2:5+inset(j-5,h-10,10);
        if (j<5 || j>=h-5) box(x+outer,y+j,w-2*outer,1,shade,0);
        else {
            box(x+outer,y+j,inner-outer,1,shade,0);
            box(x+w-inner,y+j,inner-outer,1,shade,0);
        }
    }
}
void Display::image(int x,int y,int w,int h,const Picture& pic,bool hero,int radius) {
    if (pic.pixels.empty()) {
        if (!hero) {
            box(x,y,w,h,pale,radius);
            text(x+18,y+h/2-26,32,"SV",grey);
        }
        return;
    }
    const int sx=std::min(pic.w,pic.h*w/h),sy=std::min(pic.h,pic.w*h/w);
    const int x0=(pic.w-sx)/2,y0=(pic.h-sy)/2;
    for (int j=0;j<h;j++) {
        if (j+y<0 || j+y>=720) continue;
        int pad=inset(j,h,radius);
        int line=(y0+j*sy/h)*pic.w;
        int blend=hero?std::clamp(std::min({j*2,(h-j)*2,65+std::max(0,j-282)}),0,197):255;
        for (int i=std::max(pad,clipLeft-x);i<std::min(w-pad,clipRight-x);i++) {
            auto& dst=data[(j+y)*stride+x+i];
            auto src=pic.pixels[line+x0+i*sx/w];
            dst=hero?mix(dst,src,std::min(blend,i*180/w)):src;
        }
    }
}
void Display::backdrop(const string& id,const Picture& pic,Count now) {
    constexpr int x=323,w=957,h=610;
    if (nextArt.empty() || backdropId!=id) {
        bool initial=nextArt.empty() || backdropId.empty();
        // 连按时以最后一次实际显示的混合画面为起点，不回跳，也不排队。
        if (!initial) {
            if (!fading()) previousArt.swap(nextArt);
            else if (opacity)
                for (int i=0;i<w*h;i++) previousArt[i]=mix(previousArt[i],nextArt[i],opacity);
        }
        backdropId=id;
        nextArt.resize(w*h);
        // 此时尚未绘制文字。每个新目标只需一次裁切、放大和暗色遮罩。
        image(x,0,w,h,pic,true,0);
        for (int j=0;j<h;j++) std::copy_n(data+j*stride+x,w,nextArt.data()+j*w);
        fadeStart=now;
        opacity=initial?256:0;
        if (initial) return;
    }
    if (fading()) {
        double t=std::min(1.,double(now>=fadeStart?now-fadeStart:0)/220.);
        opacity=unsigned(std::lround(256*t*t*(3-2*t)));
    }
    for (int j=0;j<h;j++) {
        auto line=data+j*stride+x;
        int start=j*w;
        if (!fading()) std::copy_n(nextArt.data()+start,w,line);
        else if (!opacity) std::copy_n(previousArt.data()+start,w,line);
        else for (int i=0;i<w;i++) line[i]=mix(previousArt[start+i],nextArt[start+i],opacity);
    }
}
void Display::bar(int x,int y,int w,Count value,Count total) {
    box(x,y,w,9,pale,4);
    if (total) box(x,y,int(double(std::min(total,value))/double(total)*w),9,accent,4);
}
void Display::button(int x,int y,int w,const string& label,bool active) {
    box(x,y,w,53,active?accent:pale,11);
    text(x+18,y+11,22,label,active?ink:white,w-30);
}
}
