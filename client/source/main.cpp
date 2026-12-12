#include "app.hpp"

namespace sv {
void App::keepAwake(bool working) {
    AppletSleep ctl;
    awake.update(ctl,nowMs(),appletGetFocusState()==AppletFocusState_InFocus && !quit,working);
}
bool App::keyboard(const char* prompt,string& value,int max,bool number,bool ipv4) {
    invalidateCheck();
    SwkbdConfig c{};
    check(swkbdCreate(&c,0),"无法启动屏幕键盘");
    swkbdConfigMakePresetDefault(&c);
    swkbdConfigSetType(&c,(number || ipv4)?SwkbdType_NumPad:SwkbdType_Normal);
    if (ipv4) swkbdConfigSetLeftOptionalSymbolKey(&c,".");
    swkbdConfigSetHeaderText(&c,prompt);
    swkbdConfigSetInitialText(&c,value.c_str());
    swkbdConfigSetReturnButtonFlag(&c,0);
    swkbdConfigSetStringLenMax(&c,max);
    char buffer[512]{};
    // 系统键盘独占前台，调用返回后由主循环按剩余时间重新取得请求。
    AppletSleep ctl;
    awake.update(ctl,nowMs(),false,false);
    auto rc=swkbdShow(&c,buffer,sizeof buffer);
    swkbdClose(&c);
    if (R_FAILED(rc)) return false;
    value=buffer;
    return true;
}
bool App::touched(int x,int y,int w,int h) const {
    return tx>=x && tx<x+w && ty>=y && ty<y+h;
}
void App::go(Page dest,int index) {
    if (dest!=Tasks) installIntent=false;
    if (dest==History) historyRow=0;
    if (dest==Tasks && index<0 && !transfer.worker.active && !transfer.job.is_null() &&
        transfer.job.value("verifiedLocal",false) && !transfer.job.contains("plan") && interrupted.is_null())
        index=1;
    open(dest,index);
    dirty=true;
}
void App::back() {
    installIntent=false;
    previous();
    dirty=true;
}
void App::activate(int index) {
    switch (page) {
    case Settings:
        if (index==7) {go(ConfirmExit);return;}
        idle();
        if (index<=2) {
            string v=index==0?serverHost:index==1?to_string(serverPort):name;
            if (!keyboard(index==0?"服务器 IPv4 地址（只填数字和点）":index==1?"端口":"本机名称",
                          v,index==0?15:index==1?5:20,index==1,index==0)) return;
            require(!v.empty(),"请填写完整内容");
            if (!index) {
                require(validServerAddress(v),"请填写服务器的 IPv4 地址，使用点分隔四组数字，不含网址前缀或端口");
                if (v==serverHost) break;
                serverHost=v;
            } else if (index==1) {
                require(v.find_first_not_of("0123456789")==string::npos,"端口应为 1 到 65535");
                auto num=std::stoi(v);
                require(num>0 && num<=65535,"端口应为 1 到 65535");
                if (num==serverPort) break;
                serverPort=num;
            } else {name=v;persist();break;}
            proposed.clear();
            online=false;status=serverHost.empty()?"未设置地址":"待测试";nextCheck=nowMs()+60000;
            row=serverHost.empty()?0:3;
        } else if (index==3) {
            if (!validServerAddress(serverHost)) {
                row=0;
                notice="请先在「服务器 IPv4」一栏填写服务器地址。";
                return;
            }
            work("正在检查 HTTPS 连接",[&]{
                require(device.net,"网络初始化失败，请检查 Wi-Fi 后重开应用");
                proposed=Api{serverHost,serverPort,{},{}}.probe();
                if (!api.token.empty() && api.pin==proposed) {
                    // 先匿名核对证书。连接时还会再次校验指纹，成功后再更新地址。
                    Api previous=api;
                    api.host=serverHost;
                    api.port=serverPort;
                    try {connect();persist();}
                    catch (const std::exception& e) {
                        api=std::move(previous);
                        online=false;
                        status=endpointEdited()?"待测试":"离线";
                        if (string(e.what()).find("授权失效")!=string::npos) {
                            status="授权已撤销";
                            profiles=bindings=saves=games=nullptr;
                            matches.clear();
                            art.erase("remote");
                            go(Pair);
                            notice="设备授权已失效。请在网页「设备与玩家」添加 Switch，核对指纹后输入新配对码。";
                            return;
                        }
                        throw;
                    }
                    notice="已确认服务器身份并连接。";
                    return;
                }
                if (!api.pin.empty() && api.pin!=proposed) {
                    online=false;status="证书已变化";
                    notice="服务器证书已与上次不同。没有发送旧凭据，请核对新指纹。";
                }
                go(Pair);
            });
        } else if (index==4) go(Players,selectedUser);
        else if (index==5) {
            requireOnline();user();
            work("正在同步档案授权",[&]{refresh();});
            go(Profiles);
        } else if (!api.token.empty()) go(Forget);
        break;
    case Pair: {
        idle();
        require(pending.is_null() && attempt.is_null() && transfer.job.is_null() && interrupted.is_null(),
                "请先处理未完成的恢复、备份、下载和安装任务");
        require(hexId(proposed),"请重新测试连接并核对证书指纹");
        string code;
        if (!keyboard("网页显示的 6 位配对码",code,6,true)) return;
        require(code.size()==6 && code.find_first_not_of("0123456789")==string::npos,"请输入 6 位数字");
        work("正在配对设备",[&]{
            Api pair{serverHost,serverPort,proposed,{}};
            auto result=pair.request("POST","/devices/pair",{{"code",code},{"name",name}});
            pair.token=field(result,"token");
            require(!pair.token.empty(),"服务器未返回设备凭据");
            auto newId=objectId(field(result,"id"));
            std::swap(api,pair);
            std::swap(deviceId,newId);
            try {persist();}
            catch (...) {
                std::swap(api,pair);
                std::swap(deviceId,newId);
                throw;
            }
            profiles=bindings=saves=games=nullptr;
            matches.clear();
            art.erase("remote");
            connect();
            go(Profiles);
        });
        break;
    }
    case Forget:
        idle();
        require(pending.is_null() && transfer.job.is_null() && attempt.is_null() && interrupted.is_null(),"请先处理上次任务");
        api.pin.clear();api.token.clear();deviceId.clear();
        persist();persist();
        online=false;status="未配对";profiles=nullptr;bindings=nullptr;saves=nullptr;games=nullptr;matches.clear();
        go(Settings);
        break;
    case Players:
        idle();user();
        selectedUser=index;selectedGame=0;
        shelf.reset(0,int(device.games.size()));
        screen.resetBackdrop();
        saves=nullptr;
        if (online) work("正在读取此玩家的版本",[&]{loadSaves();});
        go(Home);
        break;
    case Profiles: {
        requireOnline();idle();user();
        string profileId,newName=user().name;
        if (!index && !keyboard("新玩家档案名称",newName,20)) return;
        work("正在绑定本机用户",[&]{
            if (!index) profileId=field(api.request("POST","/profiles",{{"name",newName}}),"id");
            else profileId=field(profiles.at(index-1),"id");
            api.request("PUT","/bindings",{{"userId",user().key},{"profileId",objectId(profileId)}});
            refresh();
            require(profileId==profile(),"档案绑定没有生效");
        });
        go(Home);
        break;
    }
    case History: nextVersion(index);break;
    case Library: {
        requireOnline();
        require(!matches.empty(),"没有符合条件的游戏");
        focus=games.at(matches.at(index));
        free=sdFree();
        focus["local"]="本机没有安装记录";
        for (const auto& g:device.games) if (g.id==field(focus,"titleId")) {
            focus["local"]=g.installed.installed?"本机已安装，保留现有版本 "+g.version:"本机安装状态待核实";
            if (g.installed.installed) focus["installed"]=true;
        }
        art.erase("remote");
        if (!field(focus,"cover").empty() && !transfer.worker.active) {
            try {work("正在读取游戏封面",[&]{art["remote"].load(api.cover(focus));});} catch (...) {}
        }
        row=index;
        go(GameDetails,matchesDownload(focus)?1:0);
        break;
    }
    case GameDetails:
        if(index==0 && matchesDownload(focus)){go(Tasks);return;}
        requireOnline();
        if(index==2){checkGame();return;}
        require(!focus.value("installed",false),"本机已安装，已保留原版本");
        dir(home);
        invalidateCheck();
        transfer.start(api,focus);
        go(Tasks);break;
    case InstallReview:
        confirmInstallation();break;
    case Tasks:
        if (transfer.worker.active) {
            installIntent=false;
            if (!transfer.checking) transfer.pause=true;
            else notice="正在核对分段，请等待校验完成。";
        } else if (!transfer.job.is_null()) {
            requireOnline();
            work("正在核对下载任务与授权",[&]{refresh();});
            for (const auto& g:games) if (field(g,"id")==field(transfer.job,"id")) {
                if(transfer.job.contains("plan")){
                    require(interrupted.is_null(),"请先核实上次安装结果");
                    const auto plan=ContentPlan::parse(transfer.job.at("plan"),g);
                    transfer.stage(api,g,plan,user().key);
                }else transfer.start(api,g);
                return;
            }
            throw std::runtime_error("此游戏已下架或权限已撤销");
        }
        break;
    case AbortDownload:
        idle();
        if (field(focus,"kind")=="backup") {
            auto temp=home+"/"+objectId(field(attempt,"op"))+".upload.zip";
            retry.put(nullptr);attempt=nullptr;
            if (exists(temp)) erase(temp);
        } else {
            require(interrupted.is_null(),"请先核实系统结果，暂不能清理缓存");
            work("正在清理本任务的分段文件",[&]{transfer.cancel(api);});
        }
        free=sdFree();
        go(Tasks);break;
    case ConfirmExit:
        if (index!=AppMenu::Exit) return;
        installIntent=false;
        transfer.pause=true;
        quit=true;
        break;
    default: break;
    }
}
void App::command(Command choice) {
    switch (choice) {
        case Command::Back: back();return;
        case Command::Inspect:
            idle();
            if(!interrupted.is_null()){executeInstallation(true);return;}
            require(transfer.job.contains("plan"),"没有待核实的安装任务");
            focus=transfer.job;
            checkGame();return;
        case Command::Search:
            if (keyboard("搜索游戏名称或 Title ID",filter,50)) {search();row=0;}
            return;
        case Command::Refresh:
            idle();requireOnline();work("正在刷新游戏库",[&]{refresh();});row=0;
            return;
        case Command::Compare:compareSave(historyRow);return;
        case Command::Undo: {
            auto wanted=field(last(),"point");
            auto records=history();
            for (size_t i=0;i<records.size();i++) if (field(records[i],"id")==wanted) {
                nextVersion(int(i));return;
            }
            throw std::runtime_error("未找到最近一次导入前的恢复点");
        }
        case Command::Continue:activate(0);return;
        case Command::Check:
            focus=nullptr;
            try { recover(false); }
            catch (const std::exception& e) {
                if (!focus.is_null() && string(e.what()).find("进度与两份记录")==0) go(Recover);
                else throw;
            }
            return;
        case Command::Cancel:case Command::Discard:
            idle();focus={{"kind",choice==Command::Cancel?"download":"backup"}};
            go(AbortDownload);return;
    }
}
void App::input(u64 down,u64 held) {
    if (down || tx>=0) dirty=true;
    bool foreground=appletGetFocusState()==AppletFocusState_InFocus;
    if (!foreground) {
        if (page==ConfirmExit && row==AppMenu::Exit) {row=AppMenu::Resume;dirty=true;}
        installIntent=false;if (holdArmed) dirty=true;cancelHold();return;
    }
    if (!notice.empty()) {
        installIntent=false;
        cancelHold();
        if ((down&(HidNpadButton_A|HidNpadButton_B)) || touched(846,413,216,53)) notice.clear();
        return;
    }
    if (down&HidNpadButton_Plus) {installIntent=false;go(ConfirmExit);return;}
    if (down&HidNpadButton_B) {back();return;}
    const int dx=down&HidNpadButton_AnyRight?1:down&HidNpadButton_AnyLeft?-1:0;
    const int dy=down&HidNpadButton_AnyDown?1:down&HidNpadButton_AnyUp?-1:0;
    if (page==ConfirmExit) {
        cancelHold();
        const auto now=nowMs();
        const bool timed=awake.manual(now);
        if (row==AppMenu::Stop && !timed) {
            // 刚过期的「结束计时」不能将同一帧的确认转交给别的按钮。
            row=AppMenu::Resume;dirty=true;
            return;
        }
        if (dx || dy) {row=AppMenu::move(row,dx,dy,timed);return;}
        if (tx>=0 || pressed) {
            const auto hit=AppMenu::hit(tx,ty,timed);
            if (hit<0) return;
            row=hit;
            if (row==AppMenu::Exit) return; // 退出必须松开触屏后单独按 A。
        } else if (!(down&HidNpadButton_A)) return;
        if (row==AppMenu::Exit) {activate(row);return;}
        if (row==AppMenu::HalfHour) awake.start(now);
        if (row==AppMenu::TwoHours) awake.start(now,Awake::twoHours);
        if (row==AppMenu::Stop) awake.cancel();
        back();
        return;
    }
    if (modal(page)) {
        if (dx || dy) {
            if(page==InstallReview && !review.value("ready",false) && !review.value("verify",false)){
                row=1;cancelHold();return;
            }
            cancelHold();row=step(row,choices(page),dx?dx:dy);
            return;
        }
        bool tap=touched(148,512,344,53) || touched(510,512,250,53);
        if (tap) {
            cancelHold();row=tx<510?0:1;
            if(page==InstallReview && !review.value("ready",false) && !review.value("verify",false) && row==0){
                row=1;return;
            }
        }
        if(page==GameDetails){
            if(touched(778,512,260,53)){row=2;tap=true;}
            if(row==2){if(tap || (down&HidNpadButton_A))activate(2);return;}
        }
        if (row!=actionFocus(page)) {
            cancelHold();
            if (tap || (down&HidNpadButton_A)) back();
            return;
        }
        if (guarded(page)) {
            if (holdArmed) dirty=true;
            if (!confirmHold(down&HidNpadButton_A,held&HidNpadButton_A,foreground,nowMs())) return;
            if (page==Import) importSave();
            else if (page==Recover) recover(true);
            else activate(row);
        } else if ((down&HidNpadButton_A) || tap) activate(row);
        return;
    }
    if (page<=Settings) {
        if ((down&HidNpadButton_Minus) || touched(40,15,240,62)) {go(Players,selectedUser);return;}
        int tab=-1;
        if (down&HidNpadButton_L) tab=(int(page)+3)%4;
        if (down&HidNpadButton_R) tab=(int(page)+1)%4;
        if (touched(336,15,600,60)) tab=(tx-336)/150;
        if (tab>=0) {
            installIntent=false;
            go(Page(tab));
            if (page==Library && online && !transfer.worker.active)
                work("正在刷新已上架游戏",[&]{refresh();});
            return;
        }
    }
    if (page==Home) {
        syncShelf();
        int n=int(device.games.size());
        if (!n || device.users.empty()) {
            if ((down&HidNpadButton_A) || touched(58,389,246,53)) go(Settings);
            return;
        }
        if (n>5 && (down&(HidNpadButton_ZL|HidNpadButton_ZR))) {
            shelf.move((down&HidNpadButton_ZL)?-5:5,nowMs());
            selectedGame=shelf.selected();
            row=0;
            return;
        }
        if (dx || dy) {
            if (!row && dx) {
                shelf.move(dx,nowMs());
                selectedGame=shelf.selected();
            }
            row=homeFocus(row,dx,dy);
            return;
        }
        if (ty>=491 && ty<621 && shelf.hit(tx)>=0) {
            shelf.tap(tx,nowMs());
            selectedGame=shelf.selected();
            row=0;
            return;
        }
        if ((down&HidNpadButton_X) || (row==1 && (down&HidNpadButton_A)) || touched(58,344,218,53)) {
            row=1;backup();return;
        }
        if ((down&(HidNpadButton_A|HidNpadButton_Y)) || touched(296,344,190,53)) {
            idle();requireOnline();
            require(!profile().empty(),"请先在设置中绑定玩家档案");
            work("正在加载版本历史",[&]{ refresh(); });
            go(History);
        }
        return;
    }
    const auto options=commands();
    int n=rows(),count=n+int(options.size());
    row=std::clamp(row,0,count-1);
    if (page==History && row<n) historyRow=row;
    if (dx || dy) {
        if (dy || row>=n) row=step(row,count,dy?dy:dx);
        else row=n;
        return;
    }
    if (page==Library && (down&HidNpadButton_X)) {command(Command::Search);return;}
    if (page==Library && (down&HidNpadButton_Y)) {command(Command::Refresh);return;}
    if (page==History && (down&HidNpadButton_X)) {command(Command::Undo);return;}
    if (page==History && (down&HidNpadButton_Y)) {command(Command::Compare);return;}
    if (page==Tasks) {
        if (down&HidNpadButton_Y) {command(Command::Check);return;}
        if ((down&HidNpadButton_X) && !transfer.job.is_null()) {command(Command::Cancel);return;}
        if ((down&HidNpadButton_ZL) && !attempt.is_null()) {command(Command::Discard);return;}
    }
    for (int i=0;i<int(options.size());i++) {
        if (touched(58+236*i,584,220,53)) {
            row=n+i;command(options[i]);return;
        }
    }
    const int limit=page==Settings?8:5,h=page==Settings?52:83;
    if (touched(59,157,1158,limit*h)) {
        int first=std::max(0,std::min(row-limit/2,n-limit));
        auto index=first+(ty-157)/h;
        if (index<n) {row=index;activate(row);}
        return;
    }
    if (down&HidNpadButton_A) {
        if (row<n) activate(row);
        else command(options.at(row-n));
    }
}
void App::loop() {
    struct RestoreIdle {
        Awake& awake;
        ~RestoreIdle() {
            AppletSleep ctl;
            awake.update(ctl,0,false,false);
        }
    } restoreIdle{awake};
    padConfigureInput(1,HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();
    try {prepare();} catch (const std::exception& e) {notice=e.what();}
    Count lastDraw=0,lastInput=nowMs();
    while (!quit && appletMainLoop()) {
        padUpdate(&pad);
        u64 down=padGetButtonsDown(&pad),held=padGetButtons(&pad);
        HidTouchScreenState touch{};
        bool contact=hidGetTouchScreenStates(&touch,1) && touch.count;
        tx=ty=-1;
        if (contact && !pressed) {tx=touch.touches[0].x;ty=touch.touches[0].y;}
        pressed=contact;
        if (down || held || contact) lastInput=nowMs();
        try {
            // 这一帧的暂停、退出或离开任务页优先于下载线程的完成通知。
            // 按键对应的是上一帧可见的选项，不能把“暂停”解释成新的“检查安装”。
            input(down,held);
            if (quit) break;
            keepAwake(transfer.worker.active && !transfer.worker.ended());
            if (transfer.worker.active && transfer.worker.ended()) {
                const bool requested=installIntent && !transfer.pause && !down && tx<0 &&
                    page==Tasks && notice.empty() && appletGetFocusState()==AppletFocusState_InFocus;
                installIntent=false;
                transfer.finish();
                free=sdFree();dirty=true;
                if(transfer.job.value("verifiedLocal",false)){
                    if(requested && transfer.job.contains("plan")) executeInstallation(false);
                    else if (page!=ConfirmExit && notice.empty())
                        notice=transfer.job.contains("plan")?"暂存内容已校验，请在任务页检查安装。":"原包下载和 SHA-256 校验完成，未安装。";
                }
            }
            pollConnection(nowMs()-lastInput);
            // 输入和长按仍逐帧响应。静态页面也持续提交新画面供采集端读取。
            if (dirty || animating() || nowMs()-lastDraw>=95) {
                lastDraw=nowMs();
                draw();
            } else if (page==Home && !transfer.worker.active && nowMs()-lastInput>=250) {
                warmCover();
            }
        } catch (const std::exception& e) {
            installIntent=false;
            notice=e.what();dirty=true;
            heldFrom=0;holdArmed=false;
        }
        // 动画期间由帧缓冲提交限速，避免每帧额外等待 16 ms。
        if (!animating() || !notice.empty()) svcSleepThread(16000000);
    }
    quit=true;
    keepAwake(false);
    invalidateCheck();
    if (transfer.worker.active) {
        transfer.pause=true;
        try {transfer.finish();} catch (...) {}
    }
}
}

int main() {
    try {sv::App app; app.loop();return 0;}
    catch (const std::exception& e) {
        consoleInit(nullptr);
        std::printf("Switch Vault 0.2.6\nStartup failed: %s\nPress A to close\n",e.what());
        PadState pad{};
        padConfigureInput(1,HidNpadStyleSet_NpadStandard);
        padInitializeDefault(&pad);
        while (appletMainLoop()) {
            padUpdate(&pad);
            if (padGetButtonsDown(&pad)&HidNpadButton_A) break;
            consoleUpdate(nullptr);
        }
        consoleExit(nullptr);
        return 1;
    }
}
