#include "app.hpp"
#include <ctime>
namespace sv {
namespace {
const char* tabs[]={"存档管理","游戏库","传输任务","设置"};
const char* titles[]={"存档管理","游戏库","传输任务","设置","切换用户","配对服务器","绑定玩家档案",
                      "版本历史","确认导入","游戏详情","取消任务","离线回滚","解除配对","应用菜单","检查安装"};
string stamp(const Json& item) {
    auto text=field(item,"createdAt");
    if (text.size()<16) return text;
#ifdef __SWITCH__
    // 服务器返回 UTC，使用主机的时区规则（含夏令时）。查询失败保留 UTC 标志。
    static std::map<string,string> recent;
    if (auto found=recent.find(text);found!=recent.end()) return found->second;
    int y,m,d,h,n;
    if (text.back()=='Z' && std::sscanf(text.c_str(),"%4d-%2d-%2dT%2d:%2d",&y,&m,&d,&h,&n)==5 &&
        y>=1970 && y<=2200 && m>0 && m<=12 && d>0 && d<=31 && h>=0 && h<24 && n>=0 && n<60) {
        auto leap=[](int year){return year%4==0 && (year%100!=0 || year%400==0);};
        int days=d-1;
        for (int i=1970;i<y;++i) days+=365+leap(i);
        const int months[]={31,28+int(leap(y)),31,30,31,30,31,31,30,31,30,31};
        for (int i=1;i<m;++i) days+=months[i-1];
        TimeCalendarTime ct{};TimeCalendarAdditionalInfo zone{};
        if (d<=months[m-1] && R_SUCCEEDED(timeToCalendarTimeWithMyRule((u64(days)*1440+h*60+n)*60,&ct,&zone))) {
            char local[48]{};
            std::snprintf(local,sizeof local,"%04d-%02d-%02d %02d:%02d",ct.year,ct.month,ct.day,ct.hour,ct.minute);
            if(recent.size()>256) recent.clear();
            return recent[text]=local;
        }
    }
#endif
    return text.substr(0,10)+" "+text.substr(11,5)+" UTC";
}
string version(const Json& entry,const char* key="version") {
    return "v"+to_string(entry.at(key).get<int>());
}
string availability(const Game& game,const User& owner) {
    if (game.owners.count(owner.key)) return "本机有存档";
    if (game.shared) return "设备共享档  ·  仅可识别";
    return "暂无本机存档";
}
}
const Picture& App::cover(const Game& item) {
    auto prev=std::find(recentArt.begin(),recentArt.end(),item.id);
    if (prev!=recentArt.end()) recentArt.erase(prev);
    else if (recentArt.size()>=12) {
        art.erase(recentArt.front());
        recentArt.erase(recentArt.begin());
    }
    recentArt.push_back(item.id);
    auto [it,fresh]=art.try_emplace(item.id);
    if (fresh && device.ns) {
        if (!item.icon.empty()) it->second.load(item.icon);
        else it->second.load(item.picture());
    }
    return it->second;
}
void App::syncShelf() {
    int n=int(device.games.size());
    if (shelf.count!=n || (n && shelf.selected()!=selectedGame)) {
        selectedGame=std::clamp(selectedGame,0,std::max(0,n-1));
        shelf.reset(selectedGame,n);
        summaryFor=-1;
        screen.resetBackdrop();
    }
}
void App::warmCover() {
    if (!device.ns || device.users.empty() || shelf.count<=Shelf::slots ||
        shelf.count!=int(device.games.size())) return;
    // 在空闲帧预读两侧各两张，一轮最多请求一次系统图标。
    for (int i:{5,-1,6,-2}) {
        const auto& g=device.games[shelf.gameAt(i)];
        if (!art.count(g.id)) {cover(g);break;}
    }
}
int App::rows() const {
    switch (page) {
        case Players: return int(device.users.size());
        case Library: return int(matches.size());
        case Profiles: return int(profiles.size())+1;
        case Settings: return 8;
        case History: return int(history().size());
        default: return 0;
    }
}
std::vector<Command> App::commands() const {
    std::vector<Command> items;
    if (page==Library) items={Command::Search,Command::Refresh};
    if (page==History && !history().empty()) items.push_back(Command::Compare);
    if (page==History && !last().is_null()) items.push_back(Command::Undo);
    if (page==Tasks) {
        if(!interrupted.is_null())items.push_back(Command::Inspect);
        else if (!transfer.job.is_null()) {
            if(transfer.job.contains("plan") && transfer.job.value("verifiedLocal",false))
                items.push_back(Command::Inspect);
            if (!transfer.job.value("verifiedLocal",false)) items.push_back(Command::Continue);
            if (!transfer.worker.active) items.push_back(Command::Cancel);
        }
        if (!pending.is_null()) items.push_back(Command::Check);
        if (!attempt.is_null()) items.push_back(Command::Discard);
    }
    items.push_back(Command::Back);
    return items;
}
void App::buttons() {
    const auto choices=commands();
    int n=rows();
    row=std::clamp(row,0,n+int(choices.size())-1);
    for (int i=0;i<int(choices.size());i++) {
        string label;
        switch (choices[i]) {
            case Command::Search:label="搜索游戏";break;
            case Command::Compare:{
                auto records=history();
                label="只读比对";
                if(historyRow>=0 && historyRow<int(records.size()))label+=" "+version(records.at(historyRow));
                break;
            }
            case Command::Inspect:label=interrupted.is_null()?"检查安装":"核实安装";break;
            case Command::Refresh:label="刷新游戏库";break;
            case Command::Undo:label="撤销上次导入";break;
            case Command::Continue:label=transfer.worker.active?(transfer.checking?"正在校验":"暂停下载"):"继续下载";break;
            case Command::Cancel:label=transfer.job.value("verifiedLocal",false)?"清理下载缓存":"取消下载";break;
            case Command::Check:label="核对中断任务";break;
            case Command::Discard:label="取消备份";break;
            case Command::Back:label="返回";break;
        }
        screen.button(58+i*236,584,220,label,row==n+i);
    }
}
void App::savePage() {
    if (device.users.empty() || device.games.empty()) {
        screen.text(62,186,38,"暂无可用的本机进度");
        screen.text(62,265,24,"请先在游戏内保存一次。已授权的云端存档可通过设置连接后查看。",grey);
        screen.text(62,322,23,device.diagnostics,danger);
        screen.button(58,389,246,"打开设置",true);
        return;
    }
    const auto& current=game();
    // 不在动画的每一帧复制版本列表或读取 SD 卡恢复日志。
    if (dirty || summaryFor!=selectedGame) {
        auto versions=history();
        string latest=online?(versions.empty()?"尚未备份":"服务器最新  "+version(versions.front())):"离线模式";
        homeLatest=latest+"    ·    "+availability(current,user());
        // 系统给出的展示版本可能已包含 v、地区或发行标识，照原文显示。
        homeSummary=current.id+"    ·    "+(current.version.empty()?"版本未知":"游戏版本 "+current.version)+
                    "    ·    "+to_string(versions.size())+" 个存档版本";
        homeRecent="本机从未备份";
        for (const auto& v:versions) if (field(v,"deviceId")==deviceId) {
            homeRecent="本机备份  "+stamp(v);
            break;
        }
        homeImported.clear();
        importLabelPending=true;
        summaryFor=selectedGame;
    }
    if (importLabelPending && !animating()) {
        importLabelPending=false;
        auto imported=last();
        if (!imported.is_null()) homeImported="    ·    上次导入 "+version(imported);
    }
    screen.text(58,130,22,homeLatest,accent);
    screen.gameTitle(current.title);
    screen.text(58,253,21,homeSummary,grey);
    screen.text(58,290,19,online?homeRecent+homeImported:"只读浏览本机资料，连接后可查看历史",grey,780);
    screen.button(58,344,218,"备份到服务器",row==1);
    screen.button(296,344,190,"版本历史",row==2);
    screen.text(58,444,22,"我的游戏   "+to_string(selectedGame+1)+" / "+to_string(device.games.size()));
    if (device.games.size()>5) screen.text(306,448,17,"ZL / ZR   翻页",grey);
    screen.text(949,445,19,profileName(),grey,268);
    screen.clip(Shelf::left,Shelf::right);
    for (int col=shelf.column(Shelf::left);col<=shelf.column(Shelf::right-1);col++) {
        int i=shelf.gameAt(col);
        if (i<0) continue;
        auto& g=device.games[i];
        int x=Shelf::left+Shelf::pitch*col+shelf.scroll;
        if (x+Shelf::width<=Shelf::left) continue;
        screen.image(x,491,215,130,cover(g),false);
        screen.box(x,584,215,37,panel,6);
        screen.text(x+10,589,19,g.title,i==selectedGame?accent:white,194);
    }
    screen.clip();
    screen.outline(Shelf::left+shelf.focus-5,486,Shelf::width+10,140,row==0?accent:grey);
}
void App::listPage() {
    auto n=rows();
    screen.text(58,105,31,titles[page]);
    if (page==History) {
        auto point=last();
        screen.text(249,115,19,game().title+"   ·   "+profileName(),grey,570);
        if (!point.is_null()) screen.text(851,109,20,"X   撤销导入，恢复 "+version(point,"pointVersion"),accent);
    }
    if (page==Library) {
        screen.text(202,115,19,filter.empty()?"X   搜索游戏名称或 Title ID":"搜索  "+filter,grey,650);
        screen.text(776,115,18,"Y   刷新   ·   SD 可用 "+human(free),grey,338);
    }
    if (page==Settings) {
        screen.text(220,113,18,firmware+"    SD 可用 "+human(free),grey,990);
        screen.text(325,599,17,"Switch Vault 0.2.6    ·    "+(device.diagnostics.empty()?"设备  "+name:device.diagnostics),grey);
    }
    if (!n) {
        screen.text(59,240,24,!online?"请先在设置中连接服务器":page==History?
            "还没有备份，返回后按 X 备份当前进度":"没有匹配的已上架游戏",grey);
        return;
    }
    auto records=page==History?history():Json::array();
    int count=page==Settings?8:5;
    if (page==History && row<n) historyRow=row;
    int anchor=page==History?historyRow:row;
    int first=std::max(0,std::min(anchor-count/2,n-count));
    for (int i=first;i<std::min(first+count,n);i++) {
        int y=157+(i-first)*(page==Settings?52:83);
        bool active=row==i;
        string title,detail,badge;
        int x=82;
        screen.box(59,y,1158,page==Settings?46:76,active?pale:panel);
        if (active) screen.box(59,y+5,6,page==Settings?36:66,accent,2);
        if (page==Settings) {
            const string items[]={"服务器 IPv4","端口","本机名称","测试连接与配对","切换本机用户","绑定玩家档案","解除本机配对","退出程序"};
            const string values[]={serverHost.empty()?"按 A 输入服务器地址":serverHost,to_string(serverPort),name,status,device.users.empty()?"未识别":user().name,
                                   profileName(),api.token.empty()?"尚未配对":"保留所有云端记录","打开应用菜单"};
            title=items[i];badge=values[i];
        } else if (page==Players) {
            auto& item=device.users[i];
            title=item.name;detail="本机用户   "+item.key.substr(0,8);
            if (selectedUser==i) badge="当前用户";
        } else if (page==History) {
            auto& item=records.at(i);
            if(row>=n && i==historyRow)screen.box(59,y+6,5,64,grey,2);
            title=version(item)+"     "+field(item,"note");
            detail=stamp(item)+"    ·    "+field(item,"source")+"    ·    "+human(item.at("size").get<Count>());
            badge=item.value("protected",false)?"受保护":item.value("external",false)?"外部导入":"查看详情";
        } else if (page==Profiles) {
            if (i==0) {title="新建并绑定玩家档案";detail="使用当前本机用户，与其他用户分别保存";}
            else {
                auto& item=profiles.at(i-1);
                title=field(item,"name");detail=field(item,"id");
                if (profile()==field(item,"id")) badge="已绑定";
            }
        } else if (page==Library) {
            auto& item=games.at(matches.at(i));
            title=field(item,"title");
            detail=field(item,"titleId")+"   ·   "+field(item,"version")+"   ·   "+human(item.at("size").get<Count>());
            badge="可下载";
            if(matchesDownload(item)) {
                badge=transfer.worker.active?"传输中":transfer.job.value("verifiedLocal",false)?
                    (transfer.job.contains("plan")?"已暂存":"已下载，未安装"):"可继续传输";
            }
            for (const auto& g:device.games) if (g.id==field(item,"titleId")) {
                if (g.installed.installed) badge="已安装";
                else if (!g.installed.known) badge="状态未知";
                screen.image(x,y+10,65,63,cover(g));
                x+=82;
                break;
            }
        }
        screen.text(x,y+11,22,title,active?accent:white,905-x);
        if (!detail.empty()) screen.text(x,y+45,17,detail,grey,915-x);
        screen.text(934,y+(page==Settings?12:24),20,badge,active?accent:grey,268);
    }
    if (n>count && anchor<n) screen.text(1123,109,18,to_string(anchor+1)+"/"+to_string(n),white,86);
}
void App::taskPage() {
    screen.text(58,104,31,"传输任务");
    screen.box(58,159,1164,217,panel,16);
    screen.text(85,194,26,field(transfer.job,"title","游戏下载"));
    screen.text(85,238,21,transfer.status(),accent);
    if (!transfer.job.is_null()) {
        auto size=transfer.total();
        Count done=transfer.worker.active && transfer.checking ? transfer.checked.load() : transfer.bytes.load();
        screen.bar(85,287,1100,done,size);
        screen.text(85,310,19,human(done)+" / "+human(size)+"     "+to_string(size?done*100/size:0)+
                    "%      剩余 "+human(size-done)+"      "+human(transfer.speed)+"/秒",grey);
        if (!interrupted.is_null())screen.text(85,341,17,"系统结果待核实，已保留分段和操作记录。",danger);
        else if (transfer.job.value("verifiedLocal",false)) screen.text(85,341,17,
            transfer.job.contains("plan")?"已暂存，请选择检查安装。":"原包已下载，未安装。可清理下载缓存。",grey);
    }
    screen.box(58,398,1164,163,panel,16);
    screen.text(85,420,23,"存档保护");
    screen.text(85,464,19,pending.is_null()?"没有未完成的恢复任务":
                "Y   核对中断任务   ·   "+field(pending.at("target"),"titleId"),pending.is_null()?grey:danger);
    if (!attempt.is_null()) screen.text(85,507,19,
        "待重试的备份  "+field(attempt,"title")+"   ·   回到对应用户与游戏按 X 重试，或在此按 ZL 取消",danger);
}
void App::details() {
    screen.box(104,124,1072,474,panel,24);
    screen.text(148,161,32,titles[page]);
    string body,cta="确认",secondary="返回";
    if (page==Pair) {
        body=serverHost+":"+to_string(serverPort)+"    ·    "+name+
            "\n请逐位核对网页「设备与玩家」中显示的 SHA-256 指纹。\n"+
            proposed.substr(0,32)+"\n"+proposed.substr(32)+"\n确认相同后，再输入网页上的一次性配对码。";
        cta="指纹相同，输入配对码";
    } else if (page==Import) {
        // 外部标题和备注只占各自固定的一行，始终保留风险提示与完整目标标识。
        screen.text(148,216,22,game().id+"   ·   "+game().title,white,965);
        screen.text(148,252,21,version(focus)+"   "+singleLine(field(focus,"note")),white,965);
        screen.text(148,287,20,"来源   "+singleLine(field(focus,"source"),20)+"   ·   游戏 "+
                    singleLine(field(focus,"gameVersion","未知"),15),grey,965);
        screen.text(148,322,20,"目标   "+singleLine(user().name,12)+" ["+user().key.substr(0,8)+"]   ·   "+
                    singleLine(profileName(),12),white,965);
        screen.text(148,357,20,"本机游戏 "+(game().version.empty()?"未知":game().version),grey,965);
        string caution=focus.value("external",false)?"外部导入，请核实游戏与用户。":"";
        if (game().version.empty() || game().version!=field(focus,"gameVersion"))
            caution+="版本不一致或未知，可能无法读档。";
        screen.text(148,401,21,caution,danger,965);
        screen.text(148,439,21,"请先关闭游戏。导入会在本地和服务器备份后替换当前进度。",danger,965);
        cta="长按 A 两秒，备份并导入";
    } else if (page==GameDetails) {
        auto size=focus.at("size").get<Count>();
        body=singleLine(field(focus,"title"),20)+"  ·  "+singleLine(field(focus,"version"),12)+"\n"+field(focus,"titleId")+"   ·   "+field(focus,"format")+
             "    "+human(size)+"\nSD 卡可用 "+human(free)+"    ·    峰值预算 "+human(2*size+256*MiB)+
             "\n"+field(focus,"local")+"\n下载只保留原包。安装前将另外检查系统和授权。";
        cta="仅下载并校验";
        if (matchesDownload(focus)) {
            cta="查看传输任务";
            if (transfer.job.value("verifiedLocal",false) && !transfer.job.contains("plan"))
                body+="\n本机已保存校验通过的原包。";
        }
        if (art.count("remote")) screen.image(832,205,287,201,art.at("remote"));
        screen.button(778,512,260,"只读兼容性检查",row==2);
    } else if(page==InstallReview){
        const auto& idx=review.at("index");
        screen.text(148,215,21,field(focus,"titleId")+"    ·    "+singleLine(field(focus,"title"),32),white,955);
        screen.text(148,250,19,field(review,"title")+"   ·   服务器本体 "+to_string(idx.at("contentVersion").get<uint32_t>()),grey,956);
        screen.text(148,285,19,field(review,"system")+"    ·    "+field(review,"storage"),white,956);
        screen.text(148,320,19,"当前用户 "+singleLine(field(review,"name"),16)+"    ·    "+field(review,"rights"),grey,956);
        screen.text(148,355,19,"安装到 SD 卡    ·    本体 "+human(idx.at("installedSize").get<Count>())+
                    "    ·    预计还需 "+human(review.at("peak").get<Count>()),white,956);
        screen.text(148,400,20,field(review,"reason"),danger,950,3);
        cta=review.value("verify",false)?"长按 A 两秒核实内容":
            review.value("ready",false)?"长按 A 两秒下载并安装":"当前条件不支持安装";
    } else if (page==AbortDownload) {
        body=field(focus,"kind")=="backup"?"只清理本次备份的待上传副本。\n游戏存档和已提交的版本会保留。":
             "只清理本任务产生的下载分段，已安装的游戏和存档会保留。";
        cta="长按 A 两秒，确认清理";
    } else if (page==Recover) {
        body=singleLine(field(focus,"title"),25)+"   ·   "+singleLine(field(focus,"user"),12)+"\n"+field(focus,"save")+
            "\n本机文件与原档和导入版本均不相同，可能包含新进度。\n继续将以 SD 卡副本覆盖本机进度。选择返回保留现场。";
        cta="长按 A 两秒，离线回滚";
    } else if (page==Forget) {
        body="清除 SD 卡上的服务器凭据，并保留全部存档。\n如需同时撤销授权，请到网页「设备与玩家」操作。";
        cta="长按 A 两秒，解除配对";
    } else if (page==ConfirmExit) {
        const auto minutes=awake.minutes(nowMs());
        const bool working=transfer.worker.active;
        const auto button=[&](int index,const string& label) {
            const auto b=AppMenu::buttons[index];
            screen.button(b.x,b.y,b.width,label,row==index);
        };
        if (minutes || working) {
            const string status=!awake.active?"防休眠未生效":minutes?
                "计时剩余 "+to_string(minutes)+" 分钟":"任务防休眠已开启";
            screen.text(823,169,21,status,awake.active?accent:danger,308);
        }
        screen.text(148,216,20,"仅在本程序前台保持唤醒，退出后自动结束。仍可按电源键手动休眠。",grey,984);
        screen.text(148,265,24,"临时防休眠",white);
        screen.text(320,270,19,minutes?"再次选择时长会从现在重新计时":"选择要保持唤醒的时长",grey);
        button(AppMenu::HalfHour,"30 分钟");
        button(AppMenu::TwoHours,"2 小时");
        if (minutes) button(AppMenu::Stop,"结束计时");
        else {
            const auto b=AppMenu::buttons[AppMenu::Stop];
            screen.box(b.x,b.y,b.width,53,dark,11);
            screen.text(b.x+18,b.y+11,22,"未开启计时",grey);
        }
        screen.box(148,402,984,1,pale,0);
        screen.text(148,424,20,working?"正在下载。结束计时后，任务仍会保持唤醒。":
                    "下载、备份和导入期间会自动保持唤醒。",white,984);
        screen.text(148,457,19,working?"退出会暂停下载并保留断点，下次可在「传输任务」继续。":
                    "退出后回到 Homebrew Menu，已保存的配置和备份会保留。",grey,984);
        button(AppMenu::Resume,"继续使用");
        button(AppMenu::Exit,working?"暂停并退出":"退出程序");
        return;
    }
    screen.text(148,222,22,body,white,page==GameDetails?664:975,8);
    screen.button(148,512,344,cta,row==0);
    screen.button(510,512,250,secondary,row==1);
    if (heldFrom) screen.bar(148,574,344,nowMs()-heldFrom,2000);
}
void App::draw() {
    screen.start();
    if (page==Home) {
        syncShelf();
        const auto now=nowMs();
        shelf.tick(now);
        if (!device.games.empty() && !device.users.empty()) screen.backdrop(game().id,cover(game()),now);
        else screen.resetBackdrop();
    }
    screen.text(55,29,24,device.users.empty()?"本机用户":user().name,white,236);
    screen.text(299,33,19,"L",grey);
    for (int i=0;i<4;i++) {
        screen.text(355+150*i,27,23,tabs[i],int(page)==i?accent:white);
        if (int(page)==i) screen.box(355+150*i,70,91,4,accent,2);
    }
    screen.text(953,33,19,"R",grey);
    screen.text(1038,32,18,"Switch Vault",accent);
    if (awake.manual(nowMs()) || transfer.worker.active) {
        const auto left=awake.minutes(nowMs());
        string label=!awake.active?"防休眠未生效":left?"防休眠 "+to_string(left)+" 分":"任务防休眠";
        screen.text(1038,57,16,label,awake.active?grey:danger,209);
    }
    if (page==Home) savePage();
    else if (modal(page)) details();
    else {
        if (page==Tasks) taskPage(); else listPage();
        buttons();
    }
    screen.box(56,649,1166,1,pale,0);
    const string connection=serverHost.empty()?"请到设置填写服务器 IPv4 地址":
        status+"    "+serverHost+":"+to_string(serverPort);
    screen.text(57,670,18,connection,online || serverHost.empty()?accent:danger,365);
    screen.text(434,670,18,page==Home?"方向键选中   A 确认   X 备份   Y 历史   － 用户   L / R 栏目   ＋ 菜单":
                page==ConfirmExit?"上下切换行      左右选择      A 确认      B 取消":
                page==History?"方向键选中    A 确认    Y 只读比对    B 返回    ＋ 菜单":
                page<=Settings?"方向键选中      A 确认      B 返回      L / R 切换栏目      ＋ 菜单":
                "方向键选中      A 确认      B 返回      ＋ 菜单",white);
    if (!notice.empty()) {
        screen.box(165,218,950,275,accent,18);
        screen.box(168,221,944,269,panel,16);
        screen.text(203,251,23,notice,white,870,5);
        screen.button(846,413,216,"知道了",true);
    }
    screen.end();
    dirty=false;
}
}
