#include "app.hpp"
#include <cmath>
#include <iostream>

namespace sv {
// 仅替换外部服务和本测试不应执行的动作。列表点击记录索引，不打开任何文件。
int activated=-1,iconReads=0,journalReads=0;
void check(Result rc,const string& why){require(rc==0,why);}
Device::Device()=default;
Device::~Device()=default;
Worker::~Worker()=default;
Transfer::~Transfer()=default;
string Transfer::status() const {return {};}
string Game::picture() const {
    ++iconReads;
    return app ? "test-color:"+string(1,char(app)) : string{};
}
void exclusive();
Journal Restore::last() const {++journalReads;return Journal("isolated");}
void App::activate(int index){activated=index;}
void App::command(Command){throw std::runtime_error("unexpected command");}
void App::work(const string&,const std::function<void()>&){throw std::runtime_error("unexpected work");}
void App::refresh(){throw std::runtime_error("unexpected refresh");}
void App::backup(){throw std::runtime_error("unexpected backup");}
void App::recover(bool){throw std::runtime_error("unexpected recovery");}
void App::importSave(){throw std::runtime_error("unexpected import");}
}

namespace {
using namespace sv;
constexpr u64 rightKey=HidNpadButton_AnyRight,leftKey=HidNpadButton_AnyLeft;
constexpr u64 downKey=HidNpadButton_AnyDown,upKey=HidNpadButton_AnyUp;
int assertions=0,draws=0;
string scenario;
void verify(bool ok,const char* expr,int line) {
    ++assertions;
    if(!ok) throw std::runtime_error(scenario+", frame "+to_string(draws)+
        ", checks.cpp:"+to_string(line)+" failed "+expr);
}
#define EXPECT(condition) verify(bool(condition),#condition,__LINE__)

void seed(App& a,int n) {
    const string player=hash("test");
    a.device.ns=true;
    a.device.users.push_back({{},player,"测试用户"});
    a.profiles=Json::array({{{"name","测试玩家"},{"id","p"}}});
    a.bindings=Json::array({{{"userId",player},{"profileId","p"}}});
    a.games=Json::array();a.saves=Json::array();
    for(int i=0;i<n;i++) {
        Game g;
        g.app=i+1;
        g.title="测试 "+to_string(i+1);
        g.id="0100000000000"+to_string(101+i);
        g.version="v1.0";
        g.owners[player]={};
        a.device.games.push_back(g);
        a.games.push_back({{"title",g.title},{"titleId",g.id},{"size",MiB},{"version",g.version}});
        a.saves.push_back({{"titleId",a.device.games.front().id},{"profileId","p"},
                           {"saveType","account"},{"version",n-i},{"size",1024}});
    }
    a.search();
}
void key(App& a,u64 button) {
    testFrameTime+=16;
    a.input(button,button);
}
void tap(App& a,int x,int y) {
    activated=-1;
    a.tx=x;a.ty=y;
    a.input(0,0);
    a.tx=a.ty=-1;
}
void draw(App& a,u64 dt=0) {
    testFrameTime+=dt;
    a.draw();
    ++draws;
}
void settle(App& a){draw(a);draw(a,300);}
void preflight() {
    scenario="preflight ownership and foreground process";
    App a;seed(a,1);
    auto blocked=[&](auto attempt,const string& message){
        try {attempt();}
        catch (const std::runtime_error& e) { EXPECT(string(e.what()).find(message)!=string::npos);return; }
        EXPECT(false);
    };
    const auto original=a.target();
    EXPECT(original.saveDataId=="0000000000000001");
    auto other=a.user();other.key=hash("other");
    blocked([&]{a.game().target(other,"p","");},"请先用此用户进入游戏保存一次");
    auto& game=a.device.games.front();
    game.owners.clear();
    blocked([&]{a.target();},"请先用此用户进入游戏保存一次");
    game.shared=true;
    blocked([&]{a.target();},"设备共享档");
    frontProcess=2;
    blocked([]{exclusive();},"请先完全关闭游戏");
    frontProcess=1;
    exclusive();
    EXPECT(journalReads==0 && activated==-1);
}
u32 pixel(int x,int y){return framebufferPixels[y*1280+x];}
u32 coverColor(int index) {
    int id=index+1;
    return color((u32(u8(19+137*id))<<16)|(u32(u8(71+101*id))<<8)|u8(29+181*id));
}
// 按实际输出像素验证可见的五张卡及描边，不从被测的 Shelf 推导预期窗口。
void home(App& a,int selected,int first,int row=0) {
    EXPECT(a.page==Home && a.row==row && a.selectedGame==selected);
    EXPECT(!a.animating());
    int n=int(a.device.games.size());
    for(int slot=0;slot<std::min(n,5);++slot) {
        int id=(first+slot)%n,x=58+236*slot;
        EXPECT(pixel(x+100,530)==coverColor(id));
        EXPECT((pixel(x+60,488)==(row?grey:accent))==(id==selected));
    }
}
void navigation() {
    scenario="empty list";
    App empty;seed(empty,0);settle(empty);
    for(u64 k:{rightKey,leftKey,upKey,downKey}){key(empty,k);draw(empty);}
    EXPECT(empty.selectedGame==0 && !empty.animating());
    for(int n:{1,4,5,6,12}) {
        scenario="home list of "+to_string(n);
        App a;seed(a,n);settle(a);home(a,0,0);
        for(int i=1;i<n;i++) {
            key(a,rightKey);settle(a);home(a,i,std::max(0,i-4));
        }
        for(int i=n-2;i>=0;--i) {
            key(a,leftKey);settle(a);home(a,i,std::min(i,std::max(0,n-5)));
        }
        key(a,leftKey);settle(a);home(a,n-1,n>5?n-1:0);
        key(a,rightKey);settle(a);home(a,0,n>5?n-1:0);
    }
    scenario="wrap, page and buttons";
    App a;seed(a,6);settle(a);
    for(int i=0;i<6;++i){key(a,rightKey);settle(a);}
    home(a,0,2); // 屏幕依次显示 3、4、5、6、1。
    key(a,leftKey);settle(a);home(a,5,2);
    key(a,HidNpadButton_ZR);settle(a);home(a,4,1);
    key(a,HidNpadButton_ZL);settle(a);home(a,5,2);
    key(a,upKey);settle(a);home(a,5,2,1);
    key(a,rightKey);settle(a);home(a,5,2,2);
    key(a,downKey);settle(a);home(a,5,2);
    key(a,HidNpadButton_Plus);draw(a);EXPECT(a.page==ConfirmExit);
    key(a,HidNpadButton_B);settle(a);home(a,5,2);
}
void sleepMenu() {
    scenario="manual sleep controls, timer renewal and menu positions";
    App a;seed(a,3);settle(a);
    constexpr auto plus=HidNpadButton_Plus,confirm=HidNpadButton_A,cancel=HidNpadButton_B;
    const auto render=[&] {
        a.keepAwake(a.transfer.worker.active);
        draw(a);
    };
    const auto focus=[&](int index) {
        render();
        EXPECT(a.page==ConfirmExit && a.row==index);
        // 独立于正式坐标表，核对五个按钮的实际高亮位置。
        const int x[]={178,680,178,512,846};
        for (int i=0;i<5;i++) EXPECT((pixel(x[i],i<2?538:344)==accent)==(i==index));
        EXPECT(!a.quit && activated==-1);
    };
    activated=-1;
    key(a,rightKey);settle(a);
    key(a,plus);focus(0);
    EXPECT(pixel(846,344)==dark);
    key(a,upKey);focus(2);
    key(a,rightKey);focus(3);
    key(a,rightKey);focus(3); // 未计时时跳过结束按钮。
    key(a,cancel);render();
    EXPECT(a.page==Home && a.selectedGame==1 && !a.awake.manual(testFrameTime));
    key(a,plus);key(a,upKey);key(a,confirm);render();
    EXPECT(a.page==Home && a.awake.minutes(testFrameTime)==30 && sleepDisabled && pulses==1);
    key(a,plus);focus(0);
    EXPECT(pixel(846,344)==pale);
    key(a,upKey);key(a,rightKey);key(a,confirm);render();
    EXPECT(a.page==Home && a.awake.minutes(testFrameTime)==120 && pulses==1);
    const auto previous=a.awake.until;
    testFrameTime+=60*60*1000;
    key(a,plus);focus(0);
    EXPECT(a.awake.minutes(testFrameTime)==60 && pulses==2);
    key(a,upKey);key(a,rightKey);key(a,confirm);render();
    EXPECT(a.page==Home && a.awake.until>previous && a.awake.minutes(testFrameTime)==120);
    key(a,plus);key(a,upKey);key(a,rightKey);key(a,rightKey);focus(4);
    key(a,downKey|confirm);focus(0);
    key(a,upKey);key(a,rightKey);key(a,rightKey);key(a,confirm);render();
    EXPECT(a.page==Home && !a.awake.manual(testFrameTime) && !sleepDisabled);

    scenario="menu taps, gaps and timer expiration";
    key(a,plus);tap(a,900,344);focus(0);
    for(int x:{147,464,481,798,815,1132}) {tap(a,x,344);focus(0);}
    for(int y:{317,371}) {tap(a,530,y);focus(0);}
    tap(a,148,344);render();
    EXPECT(a.page==Home && a.awake.minutes(testFrameTime)==30);
    key(a,plus);tap(a,797,344);render();
    EXPECT(a.page==Home && a.awake.minutes(testFrameTime)==120);
    key(a,plus);tap(a,816,344);render();
    EXPECT(a.page==Home && !a.awake.manual(testFrameTime));
    key(a,plus);tap(a,500,344);render();
    key(a,plus);key(a,upKey);key(a,rightKey);key(a,rightKey);focus(4);
    testFrameTime=a.awake.until;
    key(a,confirm);focus(0); // 到期那一帧的 A 不能改变菜单或退出。
    EXPECT(!sleepDisabled && !a.awake.manual(testFrameTime));
    tap(a,180,538);render();
    EXPECT(a.page==Home && a.selectedGame==1 && activated==-1);

    scenario="menu exit needs separate explicit confirmation";
    key(a,plus);key(a,rightKey|confirm);focus(1);
    key(a,upKey|confirm);focus(2);
    key(a,downKey|confirm);focus(0);
    a.tx=850;a.ty=538;a.pressed=true;
    key(a,confirm);focus(1);
    a.tx=a.ty=-1;key(a,confirm);focus(1);
    a.pressed=false;
    testFocus=0;key(a,confirm);focus(0);
    testFocus=1;key(a,cancel);render();
    EXPECT(a.page==Home && !a.quit && activated==-1);
    a.transfer.worker.active=true;
    key(a,plus);tap(a,540,344);render();
    key(a,plus);tap(a,961,344);render();
    EXPECT(a.page==Home && !a.awake.manual(testFrameTime) && sleepDisabled);
    key(a,plus);tap(a,910,540);focus(1);
    const int before=pulses;
    testFocus=0;testFrameTime+=30000;
    key(a,confirm);focus(0);
    EXPECT(!sleepDisabled && pulses==before);
    testFocus=1;focus(0);
    EXPECT(sleepDisabled && pulses==before+1);
    a.transfer.worker.active=false;render();
    EXPECT(!sleepDisabled && activated==-1);
    key(a,rightKey);focus(1);key(a,confirm);
    EXPECT(activated==1); // 测试桩记录退出动作，不关闭测试进程。
    activated=-1;
}
void touches() {
    // 第五格向右滚动 80ms 时，首卡尚未完全离开。刻意等到动画理论结束时
    // 才触摸，期间不重绘，点击仍应命中上一帧实际显示的游戏。
    for(auto [x,id]:std::vector<std::pair<int,int>>{
            {80,0},{108,-1},{218,1},{464,2},{690,3},{925,4},{1133,5},{1240,-1}}) {
        scenario="right scroll tap at "+to_string(x);
        App a;seed(a,8);settle(a);
        for(int i=0;i<4;++i){key(a,rightKey);settle(a);}
        key(a,rightKey);draw(a);draw(a,80);
        EXPECT(a.animating() && pixel(1062,488)==accent);
        if(id>=0) EXPECT(pixel(x,530)==coverColor(id));
        testFrameTime+=280;
        tap(a,x,530);settle(a);home(a,id<0?5:id,id==0?0:1);
    }
    scenario="left scroll tap";
    App a;seed(a,8);settle(a);
    key(a,leftKey);draw(a);draw(a,80);
    EXPECT(pixel(1195,530)==coverColor(4));
    tap(a,1195,530);settle(a);home(a,4,0);
    for(auto page:{Library,History}) {
        scenario=page==Library?"library touch":"history touch";
        App list;seed(list,12);list.go(page);draw(list);
        for(int i=0;i<7;i++){key(list,downKey);draw(list);}
        int slot=-1;
        for(int i=0;i<5;i++) if(pixel(61,157+i*83+40)==accent) slot=i;
        EXPECT(list.row==7 && slot>=0);
        tap(list,160,157+83+36);
        EXPECT(activated==7-slot+1);
    }
}
void cache() {
    scenario="cached icon and deferred journal";
    App a;seed(a,9);
    for(auto& g:a.device.games){g.icon=g.picture();g.app=0;}
    iconReads=journalReads=0;
    settle(a);
    for(int i=0;i<4;i++){a.warmCover();EXPECT(a.art.size()==6+i);}
    EXPECT(!iconReads && journalReads==1);
    key(a,rightKey);draw(a);draw(a,180);
    EXPECT(a.importLabelPending && journalReads==1);
    key(a,leftKey);draw(a);draw(a,200);
    EXPECT(a.importLabelPending && journalReads==1);
    draw(a,20);draw(a,100);
    EXPECT(!a.importLabelPending && journalReads==2 && !iconReads);
    scenario="cache eviction and list shrink";
    App b;seed(b,21);settle(b);
    for(int i=1;i<=20;i++){
        key(b,rightKey);draw(b);draw(b,160);
        EXPECT(b.animating() && !b.shelf.moving);
        draw(b,60);home(b,i,std::max(0,i-4));
        b.warmCover();b.warmCover();
        EXPECT(b.art.size()<=12 && b.recentArt.size()<=12);
    }
    key(b,leftKey);draw(b);draw(b,35);
    b.device.games.resize(3);draw(b);home(b,2,0);
    EXPECT(b.homeSummary.find(b.game().id)!=string::npos);
    b.device.games.clear();draw(b);
    EXPECT(b.selectedGame==0 && !b.animating());
}
using Sample=std::vector<int>;
Sample background() {
    Sample out;
    for(int y=110;y<410;y+=17) for(int x=840;x<1220;x+=23)
        for(int c=0;c<3;c++) out.push_back((pixel(x,y)>>(c*8))&255);
    return out;
}
double difference(const Sample& a,const Sample& b) {
    double total=0;
    for(size_t i=0;i<a.size();i++) total+=std::abs(a[i]-b[i]);
    return total/a.size();
}
void transitions() {
    scenario="background fade and focus motion";
    App a;seed(a,12);settle(a);
    auto start=background();
    key(a,rightKey);draw(a);
    auto previous=background();
    EXPECT(previous==start);
    double peak=0,last=0;
    int changes=0;
    for(int ms=20;ms<=220;ms+=20){
        draw(a,20);
        auto current=background();
        double step=difference(previous,current),total=difference(start,current);
        peak=std::max(peak,step);
        EXPECT(total>=last);
        if(step>0.1) ++changes;
        if(ms==80){
            // 焦点正在两卡间移动，此时五张卡的几何位置均不变。
            EXPECT(pixel(58+177+60,488)==accent && pixel(58+60,488)!=accent);
            for(int i=0;i<5;i++) EXPECT(pixel(58+236*i+100,530)==coverColor(i));
        }
        last=total;previous=current;
    }
    EXPECT(last>5 && peak<last*0.30 && changes>=6);
    draw(a,300);EXPECT(background()==previous);
    for(auto k:{rightKey,leftKey,rightKey,rightKey,rightKey,rightKey,rightKey,rightKey}){
        draw(a,50);
        auto before=background();
        key(a,k);draw(a);
        EXPECT(background()==before);
    }
    settle(a);home(a,7,3);
    scenario="missing artwork";
    App missing;seed(missing,6);missing.device.games[1].app=0;settle(missing);
    auto original=background();
    key(missing,rightKey);draw(missing);EXPECT(background()==original);
    draw(missing,220);EXPECT(difference(original,background())>2);
    key(missing,leftKey);settle(missing);EXPECT(background()==original);
}
}

int main() try {
    preflight();navigation();sleepMenu();touches();cache();transitions();
    std::cout<<"PASS offline UI, draws="<<draws<<", checks="<<assertions<<"\n";
    return 0;
} catch(const std::exception& error) {
    std::cerr<<"FAIL "<<error.what()<<"\n";
    return 1;
}
