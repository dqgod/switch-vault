#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace sv {
enum Page { Home, Library, Tasks, Settings, Players, Pair, Profiles, History, Import, GameDetails,
            AbortDownload, Recover, Forget, ConfirmExit, InstallReview };
enum class Command { Search,Refresh,Undo,Compare,Continue,Cancel,Check,Discard,Inspect,Back };
struct AppMenu {
    enum { Resume, Exit, HalfHour, TwoHours, Stop, Count };
    struct Button {int x,y,width;};
    static constexpr Button buttons[Count]={
        {148,512,482},{650,512,482},{148,318,316},{482,318,316},{816,318,316}
    };
    static int hit(int x,int y,bool timed) {
        for (int i=0;i<(timed?Count:Stop);++i) {
            auto b=buttons[i];
            if (x>=b.x && x<b.x+b.width && y>=b.y && y<b.y+53) return i;
        }
        return -1;
    }
    static int move(int at,int dx,int dy,bool timed) {
        // 退出仅能从底排的「继续使用」明确右移选中，跨排不落在退出上。
        if (at==Stop && !timed) return Resume;
        if (dy) return at>=HalfHour?Resume:HalfHour;
        if (at<HalfHour) return dx>0?Exit:Resume;
        return std::clamp(at+dx,int(HalfHour),int(timed?Stop:TwoHours));
    }
};
inline int choices(Page p){return p==ConfirmExit?int(AppMenu::Count):p==GameDetails?3:2;}
inline bool modal(Page p) {
    return p==Pair || p==Import || p==GameDetails || p==AbortDownload ||
           p==Recover || p==Forget || p==ConfirmExit || p==InstallReview;
}
inline bool guarded(Page p) {
    return p==Import || p==Recover || p==Forget || p==AbortDownload || p==InstallReview;
}
inline int initialFocus(Page p) { return guarded(p)?1:0; }
inline int actionFocus(Page p) { return p==ConfirmExit?int(AppMenu::Exit):0; }
inline int step(int at,int count,int direction) {
    if (count<=0) return 0;
    at=std::clamp(at,0,count-1);
    return (at+count+(direction%count))%count;
}
inline int homeFocus(int at,int horizontal,int vertical) {
    if (vertical<0 && at==0) return 1;
    if (vertical>0) return 0;
    if (at && horizontal) return horizontal>0?2:1;
    return at;
}
struct Position { Page page; int row; };
struct Navigation {
    Page page=Home;
    int row=0;
    std::vector<Position> trail;
    uint64_t heldFrom=0,lastHold=0;
    bool holdArmed=false;
    void cancelHold() {heldFrom=0;lastHold=0;holdArmed=false;}
    void open(Page dest,int index=-1) {
        if (dest==ConfirmExit && page==ConfirmExit) return;
        if (dest<=Settings) trail.clear();
        else if (!(page==Pair && dest==Profiles)) trail.push_back({page,row});
        page=dest;
        row=index<0?initialFocus(dest):index;
        cancelHold();
    }
    void previous() {
        if (trail.empty()) {page=Home;row=0;}
        else {
            auto pos=trail.back();trail.pop_back();
            page=pos.page;row=pos.row;
        }
        cancelHold();
    }
    bool confirmHold(bool down,bool held,bool focused,uint64_t now) {
        if (!guarded(page) || row!=actionFocus(page) || !held || !focused) {
            cancelHold();
            return false;
        }
        if (holdArmed && now-lastHold>350) {cancelHold();return false;}
        if (down) {holdArmed=true;heldFrom=now;}
        lastHold=now;
        if (!holdArmed || now-heldFrom<2000) return false;
        cancelHold();
        return true;
    }
};
}
