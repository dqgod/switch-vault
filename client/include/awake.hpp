#pragma once
#include <cstdint>

namespace sv {
// 只持有当前程序自己的防休眠请求，不修改系统休眠时间。计时不写入配置文件。
struct Awake {
    using Time=std::uint64_t;
    static constexpr Time duration=30*60*1000;
    static constexpr Time twoHours=120*60*1000;
    static constexpr Time pulseInterval=20000;
    Time until=0, retryAt=0, pulseAt=0;
    bool owned=false, active=false, fallback=false, pulseOK=false;
    bool manual(Time now) const {return until>now;}
    void start(Time now,Time length=duration) {until=now+length;}
    void cancel() {until=0;}
    unsigned minutes(Time now) const {return manual(now)?unsigned((until-now+59999)/60000):0;}

    template<class Control> void update(Control& ctl,Time now,bool foreground,bool working) {
        bool wanted=foreground && (working || manual(now));
        if (!wanted) {
            if (owned && ctl.set(false)) owned=false;
            retryAt=0;active=false;fallback=false;
            return;
        }
        if (now>=retryAt) {
            bool disabled=false;
            if (!ctl.get(disabled)) disabled=false;
            else if (!disabled) {
                owned=ctl.set(true);
                if (owned && !ctl.get(disabled)) disabled=false;
            }
            fallback=!disabled;
            retryAt=now+5000;
        }
        // 即使系统已确认禁用自动休眠，也单独上报前台活动。重新计时和切换任务
        // 不得提前触发下一次上报，长时间挂起后也只补一次。
        if (now>=pulseAt) {
            pulseOK=ctl.pulse();
            pulseAt=now+pulseInterval;
        }
        active=!fallback || pulseOK;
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
