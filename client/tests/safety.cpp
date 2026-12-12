#include "engine.hpp"
#include "navigation.hpp"
#include "awake.hpp"
#include "reports.hpp"
#include "shelf.hpp"
#include <iostream>
#include <filesystem>
#include <minizip/zip.h>
using namespace sv;
namespace fs=std::filesystem;

int tests=0;
void ok(bool passed,const string& name) {
    if (!passed) throw std::runtime_error("FAIL : "+name);
    std::cout<<"OK "<<++tests<<" "<<name<<std::endl;
}
template<typename F>
void reject(F body,const string& name) {
    try { body(); }
    catch (const std::exception&) { ok(true,name);return; }
    ok(false,name);
}
void put(const string& path,const string& value) {
    File f(path,"wb");
    f.write(value.data(),value.size());
    f.close();
}
string malformed(const string& path,Json m) {
    auto name=operation()+".zip";
    auto z=zipOpen(name.c_str(),APPEND_STATUS_CREATE);
    for (auto p:{path,string("manifest.json")}) {
        string text=p==path?"abc":m.dump();
        require(!zipOpenNewFileInZip(z,p.c_str(),nullptr,nullptr,0,nullptr,0,nullptr,0,0) &&
                !zipWriteInFileInZip(z,text.data(),unsigned(text.size())) && !zipCloseFileInZip(z),"test zip");
    }
    require(!zipClose(z,nullptr),"test zip close");
    return name;
}
void testShelf() {
    constexpr int left=58,stepPx=236,width=215;
    Shelf s;
    s.reset(2,12);
    ok(s.first==0 && s.slot==2 && s.selected()==2 && s.focus==2*stepPx && !s.scroll && !s.moving,
       "shelf opens with third game in first window");
    ok(s.hit(left-1)==-1 && s.hit(left)==0 && s.hit(left+width-1)==0 &&
       s.hit(left+width)==-1 && s.hit(left+stepPx-1)==-1 && s.hit(left+stepPx)==1,
       "shelf touch bounds exclude the full gap between cards");
    s.tap(left+width,100);
    ok(s.selected()==2,"shelf gap tap preserves selection");
    s.tap(left+3*stepPx+20,200);
    s.tick(360);
    ok(s.selected()==3 && s.slot==3 && s.focus==3*stepPx && !s.moving,
       "shelf tap selects the visible game");

    s.reset(0,3);
    s.move(-1,400);
    s.tick(560);
    ok(s.selected()==2 && s.first==0 && !s.scroll && s.focus==2*stepPx && s.hit(left+3*stepPx)==-1,
       "short shelf wraps focus without scrolling or duplicate cards");
    s.reset(2,5);
    s.move(1,600);
    s.tick(650);
    const int partialFocus=s.focus;
    ok(s.moving && s.first==0 && !s.scroll && partialFocus>2*stepPx && partialFocus<3*stepPx,
       "five-card shelf advances focus on the animation clock");
    s.move(-1,650);
    ok(s.focus==partialFocus,"focus reversal starts from last drawn position");
    s.tick(810);
    ok(!s.moving && s.selected()==2 && s.focus==2*stepPx && s.first==0 && !s.scroll,
       "reversed focus settles in 160 ms");

    s.reset(2,6);
    for (uint64_t ms=1000;ms<1600;ms+=200) {
        s.move(1,ms);
        s.tick(ms+160);
    }
    ok(s.selected()==5 && s.slot==4 && s.first==1,"sixth game reaches right edge");
    s.move(1,1600);
    ok(s.moving && s.selected()==0 && s.first==2 && s.slot==4 &&
       s.scroll==stepPx && s.focus==4*stepPx,
       "sixth-to-first wrap starts one card to the right of its destination");
    s.tick(1650);
    const int partialScroll=s.scroll;
    const int visibleX=left+stepPx+partialScroll;
    ok(s.moving && partialScroll>0 && partialScroll<stepPx &&
       s.hit(visibleX)==3 && s.hit(visibleX+width)==-1,
       "shelf hit testing follows moving cards and gaps");
    s.move(-1,1650);
    ok(s.scroll==partialScroll && s.focus==4*stepPx && s.first==2,
       "reversing while scrolling preserves the rendered window and focus");
    s.tick(1810);
    ok(!s.moving && !s.scroll && s.first==2 && s.slot==3 && s.selected()==5 && s.focus==3*stepPx,
       "left returns to sixth game inside the wrapped window");
    s.move(1,1900);
    s.tick(2060);
    ok(s.first==2 && s.selected()==0 && s.gameAt(0)==2 && s.gameAt(1)==3 && s.gameAt(2)==4 &&
       s.gameAt(3)==5 && s.gameAt(4)==0 && s.hit(left+4*stepPx)==0,
       "wrapped shelf shows games 3 4 5 6 1 with correct touch mapping");
    s.move(-1,2100);
    s.tick(2260);
    ok(s.first==2 && s.selected()==5 && s.slot==3 && !s.scroll,
       "left from settled first game keeps wrapped window");

    s.reset(2,12);
    s.move(-5,2300);
    s.tick(2460);
    ok(s.selected()==9 && s.slot==2 && s.focus==2*stepPx && s.gameAt(2)==9 && !s.moving,
       "ZL wraps by five games preserving the column");
    s.move(5,2500);
    s.tick(2660);
    ok(s.selected()==2 && s.first==0 && s.slot==2 && s.focus==2*stepPx && !s.moving,
       "ZR wraps by five games preserving the column");
}
int main() try {
    struct IdleControl {
        bool held=false,available=true,pulseOK=true;
        int writes=0,pulses=0;
        bool get(bool& flag) {flag=held;return available;}
        bool set(bool flag) {++writes;held=flag;return available;}
        bool pulse() {++pulses;return pulseOK;}
    } sys;
    Awake power;
    power.update(sys,0,true,false);
    ok(!sys.held && !power.active && !sys.writes,"idle follows system preference");
    power.start(50);
    power.update(sys,51,true,false);
    ok(sys.held && power.active && power.minutes(51)==30 && sys.writes==1 && sys.pulses==1,
       "manual timer disables sleep and reports activity immediately");
    for (auto now:{52,5051,10051,15051,20050}) power.update(sys,now,true,false);
    ok(sys.pulses==1 && sys.writes==1,"checking the sleep flag does not bypass activity throttle");
    power.update(sys,20051,true,false);
    ok(sys.held && sys.pulses==2 && !power.fallback,"activity repeated after 20 seconds with sleep disabled");
    power.update(sys,20100,false,true);
    power.update(sys,85000,false,true);
    ok(!sys.held && !power.active && power.manual(85000) && sys.pulses==2,
       "background drops owned request and does not report activity even during a transfer");
    power.update(sys,85001,true,false);
    ok(sys.held && power.active && power.minutes(50+Awake::duration-1)==1 && sys.pulses==3,
       "foreground reacquires before deadline without replaying missed pulses");
    power.update(sys,50+Awake::duration,true,false);
    ok(!sys.held && !power.active && !power.manual(50+Awake::duration) && sys.pulses==3,
       "30 minute timer expires without a final pulse");
    power.start(2000000,Awake::twoHours);
    power.update(sys,2000000,true,false);
    power.start(2000001,Awake::twoHours);
    power.update(sys,2000001,true,false);
    ok(power.minutes(2000001)==120 && power.until==9200001 && sys.pulses==4,
       "two-hour renewal starts from now and does not add extra activity reports");
    power.start(9140000,Awake::twoHours);
    power.update(sys,9200001,true,false);
    ok(power.minutes(9200001)==119 && power.until==16340000 && sys.held && sys.pulses==5,
       "renewal crosses the original two-hour expiry without releasing");
    power.update(sys,16340000,true,false);
    ok(!power.active && !sys.held && !power.minutes(16340000) && sys.pulses==5,
       "renewed timer expires at its exact deadline");
    {
        Awake task;
        IdleControl ctl;
        task.start(0);
        task.update(ctl,0,true,true);
        task.cancel();
        task.update(ctl,100,true,true);
        ok(ctl.held && task.active && !task.manual(100) && ctl.pulses==1,
           "canceling manual timer does not interrupt task or send extra pulse");
        task.start(1000);
        for (int i=1;i<=7200;i++) task.update(ctl,i*1000,true,true);
        ok(ctl.held && task.active && !task.manual(7200000) && ctl.pulses==361 && ctl.writes==1,
           "two-hour task continues after manual timeout with one activity report per 20 seconds");
        task.update(ctl,7200001,true,false);
        task.update(ctl,7260000,true,false);
        ok(!ctl.held && !task.active && ctl.pulses==361,"task completion releases request and ends activity");
        ctl.held=true;int n=ctl.writes;
        task.update(ctl,7300000,true,true);task.update(ctl,7300001,false,false);
        ok(ctl.held && ctl.writes==n && ctl.pulses==362,"preexisting sleep block never cleared by us");
    }
    {
        Awake timer;
        IdleControl ctl;
        ctl.available=false;
        timer.start(0,Awake::twoHours);
        timer.update(ctl,0,true,false);
        timer.update(ctl,19999,true,false);
        ok(ctl.pulses==1 && timer.active && timer.fallback,"inactivity fallback is throttled");
        ctl.pulseOK=false;
        timer.update(ctl,20000,true,false);
        ok(!timer.active && ctl.pulses==2,"failed fallback not represented as active");
        ctl.available=true;
        timer.update(ctl,25000,true,false);
        ok(timer.active && ctl.held && ctl.pulses==2,"system retry is independent of activity reporting");
        timer.cancel();
        timer.update(ctl,26000,true,false);
        ok(!ctl.held && !timer.active && !timer.manual(26000),"stop timer releases owned block immediately");
    }
    Journal out("reports");
    const string token=hash("current");
    Json report={{"id",operation()},{"server",hash("server")},{"credential",hash(token)},
                 {"payload",{{"status","paused"}}},{"sequence",123}};
    queueReport(out,report);
    auto old=report;old["sequence"]=122;old["payload"]["status"]="failed";
    queueReport(out,old);
    ok(out.latest()==Json::array({report}) && reportPath(report).find("?seq=123")!=string::npos,
       "late progress cannot replace queued status");
    ok(reportMatches(report,hash("server"),"one",token) && !reportMatches(report,hash("other"),"one",token) &&
       !reportMatches(report,hash("server"),"one","new"),"offline report cannot cross endpoint or credential");
    auto done=report;done["sequence"]=124;done["payload"]["status"]="done";
    queueReport(out,done);queueReport(out,old);
    ok(out.latest()==Json::array({done}),"latest completion survives offline replay");
    testShelf();
    Navigation nav;
    nav.previous();
    ok(nav.page==Home && nav.row==0,"home back stays on home");
    nav.open(Library,5);
    nav.open(GameDetails);
    nav.row=step(nav.row,choices(nav.page),1);
    ok(nav.row==1 && nav.row!=actionFocus(nav.page),"detail can focus back");
    nav.row=step(nav.row,choices(nav.page),1);
    ok(nav.row==2 && nav.page==GameDetails,"install checks reachable without starting a transfer");
    nav.open(InstallReview);
    ok(nav.row==1 && nav.page==InstallReview,"default is back from install");
    nav.previous();
    ok(nav.row==2 && nav.page==GameDetails,"inspection returns to detail button");
    nav.previous();
    ok(nav.page==Library && nav.row==5,"preserve list position");
    nav.open(ConfirmExit);
    ok(nav.row==0 && nav.row!=actionFocus(nav.page),"menu defaults to continue");
    nav.open(ConfirmExit);
    nav.row=step(nav.row,choices(nav.page),1);
    ok(nav.row==actionFocus(nav.page) && nav.trail.size()==1,"explicit exit focus, no nested menu");
    nav.previous();
    ok(nav.page==Library && nav.row==5,"menu returns to exact position");
    ok(step(0,7,-1)==6 && step(6,7,1)==0 && step(0,1,1)==0,"list return and empty navigation");
    ok(step(0,57,-5)==52 && step(52,57,5)==0 && step(0,2,-5)==1 && step(0,0,-5)==0,
       "page jump wraps correctly with short or empty lists");
    ok(homeFocus(0,0,-1)==1 && homeFocus(1,1,0)==2 && homeFocus(2,0,1)==0,
       "home shelf, backup, history and return");
    for (Page p:{Import,Recover,Forget,AbortDownload,InstallReview}) {
        nav.open(p);
        ok(nav.row==1 && !nav.confirmHold(true,true,true,100),"high-risk action defaults to back");
        nav.row=0;
        nav.confirmHold(true,true,true,100);
        nav.confirmHold(false,true,false,200);
        ok(!nav.holdArmed && !nav.confirmHold(false,true,true,3000),"focus loss cancels confirmation");
        nav.confirmHold(true,true,true,100);
        nav.row=1;
        ok(!nav.confirmHold(false,true,true,200) && !nav.holdArmed,"changing selection cancels hold");
        nav.row=0;
        nav.confirmHold(true,true,true,300);
        ok(!nav.confirmHold(false,true,true,3000) && !nav.holdArmed,"long sleep gap cannot confirm");
        bool confirmed=false;
        for (int ms=0;ms<2000;ms+=100) confirmed|=nav.confirmHold(ms==0,true,true,ms+100);
        ok(!confirmed && nav.confirmHold(false,true,true,2100) && !nav.confirmHold(false,true,true,2200),
           "two-second action fires exactly once");
        nav.previous();
    }
    auto fixture=inspect("fixture.zip","010000000000F000");
    ok(fixture.nodes.at("slot/进度.dat").sha==hash("abc") && fixture.nodes.at("empty.bin").size==0 &&
       fixture.nodes.at("extra").folder(),"ZIP v1 UTF-8, zero length and empty directory");
    reject([]{inspect("fixture.zip","0100000000000000");},"wrong Title ID");
    auto sample=fixture.manifest("010000000000F000","","");
    sample["files"]=Json::array({{{"path","../escape"},{"size",3},{"sha256",hash("abc")}}});
    sample["emptyDirs"]=Json::array();
    reject([&]{inspect(malformed("save/../escape",sample),"010000000000F000");},"parent traversal");
    sample["files"][0]["path"]="slot";
    sample["files"][0]["sha256"]=hash("abd");
    reject([&]{inspect(malformed("save/slot",sample),"010000000000F000");},"manifest hash mismatch");

    const string id="0100123456789000";
    dir("local"); dir("incoming"); dir("journals");
    put("local/progress","old"); put("local/extra","obsolete");
    dir("incoming/slot"); dir("incoming/empty"); put("incoming/slot/进度","new");
    auto before=scan("local"),after=scan("incoming");
    pack("incoming","incoming.zip",after,after.manifest(id,"1.0","note"));
    ok(inspect("incoming.zip",id).nodes==after.nodes,"ZIP export and independent reread");
    auto record=[&](const string& path,int n) ->Json {
        return {{"id",to_string(n)},{"version",n},{"profileId","p"},{"titleId",id},
            {"saveType","account"},{"deleted",false},{"available",true},{"protected",true},
            {"archiveSha256",fileHash(path)},{"size",length(path)}};
    };
    Json selected=record("incoming.zip",3);
    int writes=0,fail=0,backup=5;
    bool busy=false,crash=false;
    Count capacity=MiB;
    Target t{hash("user"),"p",id,"test","1.0","0000000000000001",hash("server")};
    Restore r{"journals",t,[&](Access access,Action action) {
        bool write=access==Access::Write;
        require(!busy,"occupied");
        if (write) {
            ++writes;
            if (fail==2) throw std::runtime_error("locked");
        }
        action("local",access==Access::Inspect?0:capacity);
        if (write && (fail || crash)) {
            put("local/progress","damaged");
            if (crash) throw 42;
            fail=fail==1?0:2;
        }
    }};
    auto protect=[&](const string&,const string& p){return record(p,++backup);};
    auto run=[&]{ r.run(selected,"incoming.zip",GiB,protect); };
    {
        const auto original=scan("local").identity(),archive=fileHash("incoming.zip");
        int preflights=0,inspections=0,writeAttempts=0;
        Count quota=MiB;
        string preflightFailure,readFailure;
        bool lateFailure=false;
        Restore compare{"journals",t,[&](Access access,Action action){
            if(access==Access::Write) {++writeAttempts;throw std::runtime_error("write forbidden");}
            if(access==Access::Preflight){
                ++preflights;
                if(!preflightFailure.empty())throw std::runtime_error(preflightFailure);
            } else ++inspections;
            if(!readFailure.empty())throw std::runtime_error(readFailure);
            action("local",quota);
            if(lateFailure)throw std::runtime_error("无法读取目标存档配额，已停止导入");
        }};
        pack("local","same.zip",before,before.manifest(id,"1.0","different note"));
        auto same=record("same.zip",9);
        const auto result=compare.compare(same,"same.zip");
        ok(result.find("完全一致")!=string::npos && result.find("本机 2 个文件")!=string::npos &&
           result.find("未写入")!=string::npos && result.find("未超出配额")!=string::npos,
           "compare identical contents independent of archive note");
        auto mismatch=compare.compare(selected,"incoming.zip");
        ok(mismatch.find("不一致")!=string::npos && mismatch.find("备份 1 个文件")!=string::npos,
           "compare counts files excluding directories");
        dir("local/new-empty");
        ok(compare.compare(same,"same.zip").find("不一致")!=string::npos,"compare includes empty directory differences");
        erase("local/new-empty",true);
        put("local/progress","OLD");
        ok(compare.compare(same,"same.zip").find("不一致")!=string::npos,"compare hashes same-length local files");
        put("local/progress","old");
        quota=1;
        ok(compare.compare(selected,"incoming.zip").find("配额不足")!=string::npos,"compare reports insufficient quota without import");
        quota=0;
        ok(compare.compare(selected,"incoming.zip").find("无法确认配额")!=string::npos,"compare reports missing quota");
        quota=MiB;
        preflightFailure="无法读取目标存档配额，已停止导入 (0x0031C602)";
        auto unknown=compare.compare(same,"same.zip");
        ok(unknown.find("完全一致")!=string::npos && unknown.find("无法确认配额")!=string::npos && inspections==1,
           "quota read failure retries only Inspect and preserves uncertainty");
        readFailure="mount unavailable";
        reject([&]{compare.compare(same,"same.zip");},"Inspect failure not suppressed");
        readFailure.clear();
        preflightFailure="无法核实目标存档身份或可用配额，已停止导入";
        reject([&]{compare.compare(same,"same.zip");},"ambiguous identity must not fall back");
        preflightFailure="occupied";
        reject([&]{compare.compare(same,"same.zip");},"game still running blocks comparison");
        preflightFailure.clear();
        lateFailure=true;
        reject([&]{compare.compare(same,"same.zip");},"post-scan errors never retried as quota errors");
        lateFailure=false;
        ok(inspections==2,"only explicitly failed quota reads reached Inspect");
        const auto calls=preflights;
        for(const auto& key:{"profileId","titleId","saveType","available","deleted","id","saveId","version","archiveSha256","size"}) {
            auto bad=selected;
            bad[key]=nullptr;
            reject([&]{compare.compare(bad,"incoming.zip");},string("compare rejects malformed ")+key);
        }
        auto wrong=compare;wrong.target.user.clear();
        reject([&]{wrong.compare(selected,"incoming.zip");},"compare validates local user identifier");
        auto bad=selected;
        bad["archiveSha256"]=hash("tampering");
        reject([&]{compare.compare(bad,"incoming.zip");},"compare rejects changed archive hash");
        auto altered=after.manifest(id,"1.0","");
        altered["files"][0]["sha256"]=hash("xyz");
        auto damaged=malformed("save/slot/进度",altered);
        reject([&]{compare.compare(record(damaged,1),damaged);},"compare rejects damaged manifest despite valid outer hash");
        reject([&]{compare.compare(record("fixture.zip",1),"fixture.zip");},"compare rejects manifest title mismatch");
        ok(preflights==calls && !writeAttempts && scan("local").identity()==original &&
           fileHash("incoming.zip")==archive && list("journals").empty(),
           "compare never opens write access or creates archives, pending state or restore history");
    }
    ok(singleLine("  中文\n\r测试标题   ")=="中文 测试标题" && singleLine("测试标题",2)=="测试","NACP line breaks, UTF-8 clipping");
    capacity=0;
    r.mount(Access::Inspect,[&](const string& root,Count n){
        ok(!n && scan(root).nodes==before.nodes,"read-only inspection independent of save capacity");
    });
    reject(run,"unknown preflight quota blocks restore");capacity=MiB;
    selected["profileId"]="wrong";
    reject(run,"wrong player");
    selected["profileId"]="p";
    selected["saveType"]="device";
    reject(run,"device save blocked");
    selected["saveType"]="account";
    selected["archiveSha256"]=hash("broken");
    reject(run,"bad transport hash");
    selected=record("incoming.zip",3);
    busy=true; reject(run,"busy game"); busy=false;
    capacity=1; reject(run,"not enough target space"); capacity=MiB;
    reject([&]{ r.run(selected,"incoming.zip",0,protect); },"not enough SD space");
    reject([&]{ r.run(selected,"incoming.zip",GiB,[](auto,auto){return Json::object();}); },"server did not confirm backup");
    for(const string bad:{"id","version","deleted","size","protected"}){
        reject([&]{ r.run(selected,"incoming.zip",GiB,[&](const auto&,const string& p){
            auto response=record(p,6);
            if (bad=="id" || bad=="version") response[bad]=selected.at(bad);
            if (bad=="deleted") response[bad]=true;
            if (bad=="size") response[bad]=0;
            if (bad=="protected") response[bad]=false;
            return response;
        }); },"reject invalid protection confirmation: "+bad);
    }
    ok(!writes && scan("local").nodes==before.nodes,"preflight failures preserve original");
    run();
    auto job=r.last().latest();
    ok(job["point"]=="6" && scan("local").nodes==after.nodes && !exists("local/extra"),
       "v3 restored, protected v6, stale file removed");
    string undo="journals/"+field(job,"op")+".original.zip";
    backup++; // unrelated v7
    r.run(record(undo,6),undo,GiB,protect);
    ok(scan("local").nodes==before.nodes && r.last().latest()["point"]=="8",
       "undo by stable ID, independent v7 does not displace restore point");
    fail=1;
    reject(run,"post-commit mismatch");
    ok(scan("local").nodes==before.nodes && r.pending().latest().is_null(),"verified rollback");
    fail=3;
    reject(run,"rollback failed");
    ok(!r.pending().latest().is_null(),"pending journal retained");
    fail=0;
    auto pendingBefore=r.pending().latest(),lastBefore=r.last().latest();
    int earlierWrites=writes;
    reject([&]{r.compare(selected,"incoming.zip");},"comparison blocked during recovery");
    ok(writes==earlierWrites && r.pending().latest()==pendingBefore && r.last().latest()==lastBefore,
       "comparison preserves existing recovery and undo records");
    reject(run,"write locked while recovery pending");
    reject([&]{r.resolve(false);},"unknown current data requires consent");
    Restore other=r; other.target.user=hash("other");
    reject([&]{other.resolve(true);},"offline recovery cannot cross user boundary");
    r.resolve(true);
    ok(scan("local").nodes==before.nodes,"explicit local rollback");
    crash=true;
    try {run();} catch(int) {}
    crash=false;
    Restore restarted=r;
    reject([&]{restarted.resolve(true);},"new process cannot skip reviewing diverged save");
    reject([&]{restarted.resolve(false);},"new process reviews changed progress");
    restarted.resolve(true);
    ok(scan("local").nodes==before.nodes && restarted.pending().latest().is_null(),"offline recovery after abrupt exit");

    const auto sha=hash("abc");
    string etag="\""+sha+"\"";
    checkRange(206,"bytes 0-2/3",etag,0,3,3,sha);
    reject([&]{checkRange(200,"bytes 0-2/3",etag,0,3,3,sha);},"reject 200 on Range");
    reject([&]{checkRange(206,"bytes 1-3/3",etag,0,3,3,sha);},"wrong range");
    reject([&]{checkRange(206,"bytes 0-2/3","other",0,3,3,sha);},"wrong ETag");
    reject([&]{checkRange(401,"","",0,3,3,sha);},"revoked device");
    reject([&]{checkCapacity(10*GiB,6*GiB,0);},"insufficient peak capacity");
    Segments s{"journals",3,sha};
    s.append(0,"ab");
    reject([&]{s.append(0,"ab");},"duplicate segment");
    s.append(s.offset(),"c"); s.verify([](auto){});
    put(s.part(0),"bad");
    reject([&]{s.verify([](auto){});},"corrupt complete package");
    s.cancel();
    Segments large{"journals",4*GiB+3,sha};
    for (int i=0;i<16;i++) {
        put(large.part(i),"");
        fs::resize_file(large.part(i),Segments::partSize);
    }
    ok(large.offset()==4*GiB,"64-bit offset crosses 4 GiB using sparse parts");
    large.append(large.offset(),"abc");
    ok(large.offset()==4*GiB+3 && length(large.part(16))==3,"resume above 4 GiB");
    large.cancel();
    ok(exists("fixture.zip") && !exists(large.part(0)),"task-scoped cancel");
    ok(installedState(false,true,{true,true,true,1},1)==InstallState::Unsupported &&
       installedState(true,false,{true,true,true,1},1)==InstallState::Failed &&
       installedState(true,true,{true,true,true,2},1)==InstallState::Pending &&
       installedState(true,true,{true,true,false,1},1)==InstallState::Pending,
       "no success on unsupported/failed/unverified/wrong storage");
    std::cout<<"PASS "<<tests<<" isolated checks"<<std::endl;
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
