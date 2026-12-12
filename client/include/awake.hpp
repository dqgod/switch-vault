#pragma once
#include <cstdint>

namespace sv {
// 只持有当前程序自己的防休眠请求，不修改系统休眠时间。计时不写入配置文件。
struct Awake {
    using Time=std::uint64_t;
    static constexpr Time duration=30*60*1000;
    Time until=0, retryAt=0;
    bool owned=false, active=false, fallback=false;
    bool manual(Time now) const {return until>now;}
    void toggle(Time now) {until=manual(now)?0:now+duration;retryAt=0;}
    unsigned minutes(Time now) const {return manual(now)?unsigned((until-now+59999)/60000):0;}

    template<class Control> void update(Control& ctl,Time now,bool foreground,bool working) {
        bool wanted=foreground && (working || manual(now));
        if (!wanted) {
            if (owned && ctl.set(false)) owned=false;
            retryAt=0;active=false;fallback=false;
            return;
        }
        if (now<retryAt) return;
        bool disabled=false;
        if (ctl.get(disabled) && !disabled && ctl.set(true)) {
            owned=true;
            if (!ctl.get(disabled)) disabled=false;
        }
        fallback=!disabled;
        active=disabled || ctl.pulse();
        retryAt=now+(disabled?5000:active?20000:5000);
    }
};
#ifdef __SWITCH__
struct AppletSleep {
    bool get(bool& flag) const {return R_SUCCEEDED(appletIsAutoSleepDisabled(&flag));}
    bool set(bool flag) const {return R_SUCCEEDED(appletSetAutoSleepDisabled(flag));}
    bool pulse() const {return R_SUCCEEDED(appletReportUserIsActive());}
};
#endif
}
