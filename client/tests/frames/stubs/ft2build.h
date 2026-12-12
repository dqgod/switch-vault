#pragma once
// 供正式 Display 编译的空字形接口。字宽走 Display::glyph 的默认分支。
#define FT_FREETYPE_H "ft2build.h"
using FT_Library=int*;
using FT_Byte=unsigned char;
using FT_UInt=unsigned;
struct TestGlyph {
    struct { int x; } advance;
    int bitmap_left,bitmap_top;
    struct { int width,rows,pitch; FT_Byte* buffer; } bitmap;
};
struct TestFace {TestGlyph* glyph;};
using FT_Face=TestFace*;
constexpr int FT_LOAD_RENDER=0;
inline int FT_Init_FreeType(FT_Library*){return 0;}
inline int FT_New_Memory_Face(FT_Library,FT_Byte*,unsigned,int,FT_Face* face){
    static TestFace placeholder{};
    *face=&placeholder;
    return 0;
}
inline unsigned FT_Get_Char_Index(FT_Face,unsigned){return 0;}
inline int FT_Set_Pixel_Sizes(FT_Face,int,int){return 1;}
inline int FT_Load_Glyph(FT_Face,unsigned,int){return 1;}
inline void FT_Done_Face(FT_Face){}
inline void FT_Done_FreeType(FT_Library){}
