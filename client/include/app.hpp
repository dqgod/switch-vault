#pragma once
#include "display.hpp"
#include "transfer.hpp"
#include "navigation.hpp"
#include "shelf.hpp"
#include "awake.hpp"
#include "install_system.hpp"
#include <mutex>

namespace sv {
bool validServerAddress(const string& host);

struct App : Navigation {
    Device device;
    Display screen;
    Transfer transfer;
    // 设置页未确认的地址与已配对凭据分开，改名和后台重连只使用已保存的服务器。
    Api api{"",8443,{},{}};
    string serverHost;
    int serverPort=api.port;
    bool endpointEdited() const {return serverHost!=api.host || serverPort!=api.port;}
    Journal config{home+"/server"},outbox{home+"/reports"},retry{home+"/backup"};
    Json profiles,bindings,games,saves,focus,pending,attempt;
    string name="我的 Switch",deviceId,firmware,notice,filter,status="未设置地址",proposed;
    bool online=false,quit=false,dirty=true,pressed=false;
    Count free=0,nextCheck=0;
    int selectedUser=0,selectedGame=0,historyRow=0,tx=-1,ty=-1;
    PadState pad{};
    Shelf shelf;
    Awake awake;
    void keepAwake(bool working);
    std::vector<string> recentArt;
    string homeLatest,homeSummary,homeRecent,homeImported;
    bool importLabelPending=false;
    int summaryFor=-1;
    bool animating() const {return page==Home && (shelf.moving || screen.fading());}
    void syncShelf();
    void warmCover();
    std::map<string,Picture> art;
    std::vector<int> matches;
    void loop();
    void draw();
    void savePage();
    void listPage();
    void taskPage();
    void details();
    void input(u64,u64);
    void activate(int);
    void back();
    void go(Page,int index=-1);
    std::vector<Command> commands() const;
    void command(Command);
    void buttons();
    void work(const string&,const std::function<void()>&);
    void refresh();
    void loadSaves();
    void prepare();
    void connect();
    void pollConnection(Count quietMs);
    void invalidateCheck();
    void backup();
    void compareSave(int index);
    bool matchesDownload(const Json&) const;
    void importSave();
    void recover(bool);
    void report(const Json&,const string&);
    void syncReports();
    void nextVersion(int);
    bool touched(int x,int y,int w,int h) const;
    string profile() const;
    string profileName() const;
    User user() const;
    const Game& game() const;
    Json history() const;
    Target target() const;
    Json last() const;
    void requireOnline() const;
    void idle() const;
    int rows() const;
    void search();
    void persist();
    bool installIntent=false;
    Json review,interrupted;
    std::mutex installMutex;
    string phase;
    Count phaseOffset=0,phaseTotal=0;
    void checkGame();
    void confirmInstallation();
    void executeInstallation(bool verifyOnly);
    void installationProgress(const string&,Count,Count);
    const Picture& cover(const Game&);
    bool keyboard(const char* prompt,string& value,int max,bool number=false,bool ipv4=false);

    // 心跳线程只持有发起时的副本。结束后由主线程检查归属、换入结果。
    struct ConnectionUpdate {
        Api endpoint;
        string device,user;
        Json profiles,bindings,saves,games,queue,left;
        bool reconnect=false;
        std::atomic<bool> obsolete{false};
    };
    std::shared_ptr<ConnectionUpdate> update;
    Worker heartbeat;
};
}
