#pragma once
#include "navigation.hpp"
#include <cmath>

namespace sv {
// 交互始终使用目标索引。滚动量和焦点像素只供渲染、触摸命中使用。
struct Shelf {
    static constexpr int left=58, pitch=236, width=215, slots=5;
    static constexpr int right=left+(slots-1)*pitch+width;
    int count=0,first=0,slot=0,scroll=0,focus=0;
    bool moving=false;

    int gameAt(int i) const {
        if (!count || (count<=slots && (i<0 || i>=count))) return -1;
        return step(first,count,i);
    }
    int selected() const {return gameAt(slot);}
    void reset(int index,int total) {
        count=std::max(0,total);
        index=std::clamp(index,0,std::max(0,count-1));
        first=std::max(0,index-slots+1);
        slot=index-first;
        scroll=0;focus=slot*pitch;moving=false;
    }
    void move(int delta,uint64_t now) {
        if (!delta || count<2) return;
        if (count<=slots) slide(0,step(slot,count,delta),now);
        else if (delta==slots || delta==-slots) slide(delta,slot,now);
        else {
            int next=std::clamp(slot+delta,0,slots-1);
            slide(slot+delta-next,next,now);
        }
    }
    void tick(uint64_t now) {
        if (!moving) return;
        auto elapsed=now>=started?now-started:0;
        if (elapsed>=160) {
            scroll=0;focus=slot*pitch;moving=false;
            return;
        }
        double t=double(elapsed)/160;
        // 快速起步，接近目标时减速，避免连按时停在原处。
        double remaining=(1-t)*(1-t);
        scroll=int(std::lround(originScroll*remaining));
        focus=slot*pitch+int(std::lround((originFocus-slot*pitch)*remaining));
    }
    int hit(int x) const {
        if (x<left || x>=right) return -1;
        int i=column(x);
        if (x-(left+scroll+i*pitch)>=width) return -1;
        return gameAt(i);
    }
    void tap(int x,uint64_t now) {
        if (hit(x)<0) return;
        int i=column(x),next=std::clamp(i,0,slots-1);
        slide(i-next,next,now);
    }
    int column(int x) const {
        int offset=x-left-scroll;
        return offset/pitch-(offset%pitch<0);
    }
private:
    int originScroll=0,originFocus=0;
    uint64_t started=0;
    void slide(int shift,int next,uint64_t now) {
        if (!shift && slot==next) return;
        // 改变参考列时抵消整排偏移，上一帧仍在原位。跨越首尾也只滚一格。
        first=step(first,count,shift);
        slot=next;
        scroll+=shift*pitch;
        originScroll=scroll;originFocus=focus;
        started=now;
        moving=scroll!=0 || focus!=slot*pitch;
    }
};
}
