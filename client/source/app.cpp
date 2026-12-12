#include "app.hpp"
#include "reports.hpp"

namespace sv {
namespace {
Json uploadReports(const Api& endpoint,const string& device,const Json& queue,
                   const std::atomic<bool>* stop=nullptr) {
    Json left=Json::array();
    for (const auto& item:queue) {
        if (stop && stop->load()) return queue;
        try {
            if (!reportMatches(item,endpoint.pin,device,endpoint.token)) {
                left.push_back(item);continue;
            }
            endpoint.request("PUT",reportPath(item),item.at("payload"));
            if (!field(item,"release").empty())
                endpoint.request("POST","/saves/"+objectId(field(item,"release"))+"/release",item.at("body"));
        } catch (...) { left.push_back(item); }
    }
    return left;
}
Json fetchVersions(const Api& endpoint,const string& profile) {
    if (profile.empty()) return Json::array();
    auto versions=endpoint.request("GET","/saves?profileId="+objectId(profile)+"&saveType=account");
    require(versions.is_array(),"版本响应错误");
    return versions;
}
}
void App::work(const string& label,const std::function<void()>& fn) {
    invalidateCheck();
    Worker worker;
    worker.start(fn);
    auto started=nowMs();
    while (!worker.ended()) {
        keepAwake(true);
        if (!appletMainLoop()) {
            quit=true;
            break;
        }
        screen.start();
        screen.text(60,48,29,"Switch Vault",accent);
        screen.box(200,230,880,236,panel,21);
        string stage;
        Count position,total;
        {
            std::lock_guard<std::mutex> lock(installMutex);
            stage=phase;position=phaseOffset;total=phaseTotal;
        }
        screen.text(246,269,33,stage.empty()?label:stage,white,790,2);
        screen.text(248,369,21,awake.active?"任务期间防休眠。完成前请勿手动休眠或关闭应用。":
                    "请保持主机唤醒。完成前请勿关闭应用。",grey);
        screen.box(245,428,790,6,pale,3);
        auto at=(nowMs()-started)%1800;
        if(total){
            screen.bar(245,425,790,position,total);
            screen.text(252,332,19,human(position)+" / "+human(total),accent);
        } else screen.box(245+int(at<900?at:1800-at)*640/900,428,150,6,accent,3);
        screen.end();
        svcSleepThread(12000000);
    }
    dirty=true;
    worker.join();
}
User App::user() const {
    require(!device.users.empty(),"没有本机用户，请先创建用户");
    return device.users.at(selectedUser);
}
const Game& App::game() const {
    require(!device.games.empty(),"没有可用游戏，请先在游戏中保存进度");
    return device.games.at(selectedGame);
}
void App::requireOnline() const {
    require(!serverHost.empty(),"请到设置填写服务器 IPv4 地址");
    require(!endpointEdited(),"请到设置选择「测试连接与配对」以确认新地址");
    require(online,"请在设置中测试连接并配对");
}
void App::idle() const {
    require(!transfer.worker.active,"请先到任务页暂停下载");
}
string App::profile() const {
    if (!device.users.empty())
        for (const auto& b:bindings) if (field(b,"userId")==user().key) return field(b,"profileId");
    return {};
}
string App::profileName() const {
    auto id=profile();
    for (const auto& p:profiles) if (field(p,"id")==id) return field(p,"name");
    return "未绑定档案";
}
Target App::target() const {
    require(!profile().empty(),"请在设置中绑定此用户的玩家档案");
    return game().target(user(),profile(),api.pin);
}
Json App::history() const {
    auto records=Json::array();
    if (device.games.empty()) return records;
    auto p=profile();
    for (auto& s:saves) if (field(s,"titleId")==game().id && field(s,"profileId")==p &&
                            field(s,"saveType")=="account") records.push_back(s);
    return records;
}
Json App::last() const {
    if (device.users.empty() || device.games.empty() || profile().empty() || !game().owners.count(user().key))
        return nullptr;
    return Restore{home,target(),{}}.last().latest();
}
void App::persist() {
    invalidateCheck();
    dir(home);
    config.put({{"host",api.host},{"port",api.port},{"pin",api.pin},{"name",name},
                {"token",api.token},{"deviceId",deviceId}});
}
void App::prepare() {
    firmware=hos();
    work("正在读取本机用户和存档",[&]{
        free=sdFree();
        pending=Journal(home+"/pending").latest();
        interrupted=installationRecord().latest();
        attempt=retry.latest();
        auto c=config.latest();
        if (!c.is_null()) {
            api={field(c,"host"),c.value("port",api.port),field(c,"pin"),field(c,"token")};
            name=field(c,"name",name);deviceId=field(c,"deviceId");
        }
        serverHost=api.host;
        serverPort=api.port;
        if (!serverHost.empty()) status="未配对";
        device.enumerate();
        transfer.load();
    });
    if (!pending.is_null()) {
        go(Tasks);
        notice="发现中断的导入。请先按 Y 核对原档，未确认前不会自动覆盖。";
    } else if (!api.token.empty() && !serverHost.empty()) {
        status=device.net?"正在连接":"网络不可用";
        nextCheck=0;
    }
    if(!interrupted.is_null() && pending.is_null()){
        go(Tasks);
        notice="检测到未核实的安装。请保留缓存并在任务中选择「核实安装」。";
    }
}
void App::search() {
    matches.clear();
    for (size_t i=0;i<games.size();i++) {
        auto& g=games.at(i);
        if (lower(field(g,"title")+field(g,"titleId")).find(lower(filter))!=string::npos)
            matches.push_back(int(i));
    }
}
void App::loadSaves() {
    saves=fetchVersions(api,profile());
}
void App::refresh() {
    profiles=api.request("GET","/profiles");
    bindings=api.request("GET","/bindings");
    require(profiles.is_array() && bindings.is_array(),"玩家档案格式错误");
    loadSaves();
    games=api.request("GET","/games");
    require(games.is_array(),"游戏库响应错误");
    search();
}
void App::connect() {
    require(device.net,"网络服务不可用，请重新启动");
    online=false;
    status="离线";
    nextCheck=nowMs()+30000;
    api.probe();
    refresh();
    online=true;
    status="已连接";
    nextCheck=nowMs()+45000;
    syncReports();
}
void App::syncReports() {
    auto queue=outbox.latest();
    if (!queue.is_array()) return;
    auto left=uploadReports(api,deviceId,queue);
    if (left!=queue) outbox.put(left);
}
void App::invalidateCheck() {
    if (update) update->obsolete.store(true);
}
void App::pollConnection(Count quietMs) {
    const bool canRefresh=!quit && !transfer.worker.active && !api.token.empty() &&
        !serverHost.empty() && !endpointEdited() &&
        device.net && page<=Settings && pending.is_null() && notice.empty() &&
        appletGetFocusState()==AppletFocusState_InFocus;
    if (heartbeat.active) {
        if (!heartbeat.ended()) return;
        auto state=std::move(update);
        string error;
        try { heartbeat.join(); }
        catch (const std::exception& e) { error=e.what(); }
        catch (...) { error="连接中断"; }
        const auto& origin=state->endpoint;
        if (!canRefresh || state->obsolete.load() || state->device!=deviceId ||
            origin.host!=api.host || origin.port!=api.port || origin.pin!=api.pin || origin.token!=api.token ||
            state->user!=(device.users.empty()?string{}:user().key)) {
            // 旧会话的回包不能覆盖刚完成的备份、配对或用户切换。
            if (!online && status!="待测试") nextCheck=nowMs()+1000;
            return;
        }
        dirty=true;
        if (!error.empty()) {
            online=false;
            status="离线";
            nextCheck=nowMs()+30000;
            const bool revoked=error.find("授权失效")!=string::npos;
            const bool changed=error.find("证书指纹")!=string::npos;
            if (error.find("协议不兼容")!=string::npos) status="协议不兼容，请升级";
            if (revoked || changed) {
                status=revoked?"授权已撤销":"证书已变化";
                profiles=bindings=saves=games=nullptr;
                matches.clear();
            }
            return;
        }
        profiles=std::move(state->profiles);
        bindings=std::move(state->bindings);
        saves=std::move(state->saves);
        if (state->reconnect) {
            games=std::move(state->games);
            search();
            if (page==Library) row=0;
        }
        online=true;status="已连接";nextCheck=nowMs()+45000;
        if (state->queue.is_array() && state->left!=state->queue) {
            // 并行到达的新上报必须保留。旧上报使用操作编号，可安全重放。
            if (outbox.latest()==state->queue) outbox.put(state->left);
        }
        return;
    }
    if (!canRefresh || nowMs()<nextCheck || (nextCheck && quietMs<3000)) return;
    nextCheck=nowMs()+30000;
    auto state=std::make_shared<ConnectionUpdate>();
    state->endpoint=api;
    state->device=deviceId;
    if (!device.users.empty()) state->user=user().key;
    state->reconnect=!online;
    try {state->queue=outbox.latest();} catch (...) {state->queue=nullptr;}
    heartbeat.start([state]{
        const auto& remote=state->endpoint;
        if (state->reconnect) remote.probe();
        if (state->obsolete) return;
        state->bindings=remote.request("GET","/bindings");
        if (state->obsolete) return;
        state->profiles=remote.request("GET","/profiles");
        require(state->profiles.is_array() && state->bindings.is_array(),"玩家档案格式错误");
        // 两次读取之间管理员可能刚好撤销了档案。只接受本机仍有权限的映射。
        std::set<string> allowed;
        for (const auto& p:state->profiles) allowed.insert(objectId(field(p,"id")));
        string profileId;
        Json visible=Json::array();
        for (const auto& b:state->bindings) {
            auto id=field(b,"profileId");
            if (!allowed.count(id)) continue;
            visible.push_back(b);
            if (!state->user.empty() && field(b,"userId")==state->user) profileId=id;
        }
        state->bindings=std::move(visible);
        if (state->obsolete) return;
        state->saves=fetchVersions(remote,profileId);
        if (state->obsolete) return;
        if (state->reconnect) {
            state->games=remote.request("GET","/games");
            require(state->games.is_array(),"游戏库响应错误");
        }
        if (state->queue.is_array()) state->left=uploadReports(remote,state->device,state->queue,&state->obsolete);
    });
    update=std::move(state);
}
void App::report(const Json& job,const string& state) {
    const auto& key=job.at("target");
    Json payload={{"kind","restore"},{"name",field(key,"titleId")},{"size",0},{"offset",0},
                  {"status",state},{"message",state=="done"?"写后复核完成":"已核实原进度"}};
    queueReport(outbox,{{"id",job.at("op")},{"server",key.at("server")},{"device",deviceId},{"payload",payload},
                     {"release",state=="done"?field(job,"previous"):""},
                     {"body",{{"userId",key.at("userId")},{"replacementId",job.at("point")}}}});
}
void App::backup() {
    idle();requireOnline();
    auto t=target();
    string note;
    if (attempt.is_null()) {
        if (!keyboard("备份备注（可以留空）",note,48)) return;
    } else {
        require(attempt.at("target")==t.key() && field(attempt,"device")==deviceId,
                "有未完成的备份，请先到任务页处理");
        note=field(attempt,"note");
        t.title=singleLine(field(attempt,"title"));
    }
    work(attempt.is_null()?"正在只读导出并上传备份":"正在重试同一份备份",[&]{
        if (attempt.is_null()) {
            dir(home);
            string op=operation(),path=home+"/"+op+".upload.zip";
            try {
                mountSave(t,user())(Access::Inspect,[&](const string& root,Count){
                    auto tree=scan(root);
                    require(sdFree()>=tree.bytes+16*MiB,"SD 卡空间不足，无法暂存备份");
                    pack(root,path,tree,tree.manifest(t.id,t.version,note));
                });
                attempt={{"op",op},{"note",note},{"target",t.key()},{"sha",fileHash(path)},
                         {"title",t.title},{"device",deviceId}};
                retry.put(attempt);
            } catch (...) {
                if (attempt.is_null() && exists(path)) erase(path);
                throw;
            }
        }
        string op=objectId(field(attempt,"op")),path=home+"/"+op+".upload.zip";
        require(fileHash(path)==field(attempt,"sha"),"待上传副本已损坏，请在任务页取消");
        auto result=api.upload(t,path,note,op,false);
        notice="已备份为 v"+to_string(result.at("version").get<int>())+"，服务器摘要核对通过。";
        // 服务器已确认。清理或历史刷新失败不能被当作本次上传失败。
        try {
            retry.put(nullptr);
            attempt=nullptr;
        } catch (...) {
            notice+=" 本机任务记录未清理，已保留同一份备份供下次核对。";
        }
        if (attempt.is_null()) {
            try {erase(path);} catch (...) {notice+=" SD 卡临时副本未能删除。";}
        }
        try {free=sdFree();} catch (...) {notice+=" SD 卡余量暂时不可用。";}
        try {
            if (!saves.is_array()) saves=Json::array();
            auto pos=std::find_if(saves.begin(),saves.end(),[&](const Json& v){
                return field(v,"id")==field(result,"id");
            });
            if (pos==saves.end()) saves.insert(saves.begin(),result);
            else *pos=result;
        } catch (...) {notice+=" 版本列表稍后更新。";}
        // 心跳会重新拉取授权及版本列表，无需让成功弹窗再等待一次网络往返。
        nextCheck=0;
    });
    go(Home);
}
void App::compareSave(int index) {
    idle(); requireOnline();
    const auto all=history();
    require(index>=0 && index<int(all.size()),"请先选择一个版本");
    const auto selected=all.at(index);
    const auto t=target();
    const auto account=user();
    require(pending.is_null() && interrupted.is_null(),"请先核对未完成的任务");
    require(t.id!="010000000000F000","禁止将合成测试存档用于主机");
    work("只读比对备份和本机进度",[&]{
        require(field(api.binding(t.user),"profileId")==t.profile,"当前用户的绑定已更改，请重新核对");
        auto size=selected.at("size").get<Count>();
        require(size && size<=maxZip && sdFree()>=size+16*MiB,"SD 空间不足或存档大小无效");
        const auto path=home+"/"+operation()+".compare.zip";
        require(!exists(path),"临时文件已存在，请返回重试");
        try {
            api.archive(selected,path);
            const auto source=mountSave(t,account);
            const Restore readonly{home,t,[&](Access mode,Action action){
                require(mode==Access::Inspect || mode==Access::Preflight,"只读比对禁止写入");
                source(mode,action);
            }};
            notice=readonly.compare(selected,path);
        } catch (...) {
            if (exists(path)) erase(path);
            throw;
        }
        try {erase(path);} catch (...) {notice+=" 临时 ZIP 未能清理。";}
    });
}
bool App::matchesDownload(const Json& item) const {
    const auto& job=transfer.job;
    return job.is_object() && item.is_object() && field(job,"server")==api.pin &&
        field(job,"device")==hash(api.token) && field(job,"id")==field(item,"id") &&
        field(job,"titleId")==field(item,"titleId") && field(job,"sha256")==field(item,"sha256");
}
void App::nextVersion(int index) {
    const auto records=history();
    require(index>=0 && index<int(records.size()),"未找到可导入的版本");
    target();
    focus=records.at(index);
    require(field(focus,"titleId")!="010000000000F000","合成联调存档禁止恢复到主机");
    row=index;
    go(Import);
}
void App::importSave() {
    idle(); requireOnline();
    require(interrupted.is_null() && attempt.is_null(),"请先在任务页核对上次安装或未完成的备份");
    const auto t=target();
    auto save=mountSave(t,user());
    Restore r{home,t,save};
    r.device=deviceId;
    r.onResult=[this](const Json& job,const string& state){report(job,state);};
    require(r.pending().latest().is_null(),"请先处理未完成的恢复任务");
    auto before=last();
    work("正在核实目标、保护原档并导入",[&]{
        require(field(api.binding(t.user),"profileId")==t.profile,"档案绑定已更改，请重新核实");
        save(Access::Preflight,[&](const string& path,Count) {
            auto actual=scan(path);
            require(!actual.nodes.empty(),"请先在游戏中保存一次");
            require(sdFree()>=actual.bytes+focus.at("size").get<Count>()+16*MiB,"SD 卡空间不足，无法保留两份进度");
        });
        dir(home);
        auto path=home+"/"+operation()+".download.zip";
        require(!exists(path),"临时文件已存在，请返回重试");
        string protectionId;
        try {
            api.archive(focus,path);
            r.run(focus,path,sdFree(),[&](const string& op,const string& original){
                protectionId=op;
                Json point;
                try { point=api.upload(t,original,"导入前自动备份",op,true); }
                catch (const std::exception&) {
                    // 响应丢失时重发同一份文件，仍使用原操作号。
                    point=api.upload(t,original,"导入前自动备份",op,true);
                }
                auto records=api.request("GET","/saves?profileId="+objectId(t.profile)+"&titleId="+t.id+"&saveType=account");
                require(field(api.binding(t.user),"profileId")==t.profile,"保护期间玩家绑定已改变，已取消导入");
                require(std::any_of(records.begin(),records.end(),[&](const Json& s){
                    return field(s,"id")==field(focus,"id") && field(s,"archiveSha256")==field(focus,"archiveSha256") &&
                           s.at("version")==focus.at("version") && s.at("available")==true && s.at("deleted")==false;
                }),"原版本已下架、删除或变化，已取消导入");
                for (const auto& item:records)
                    if (field(item,"id")==field(point,"id") && field(item,"archiveSha256")==field(point,"archiveSha256"))
                        return item;
                throw std::runtime_error("无法回查保护副本，已停止写入");
            });
        } catch (...) {
            pending=r.pending().latest();
            if (!protectionId.empty()) {
                try {
                    const bool unresolved=!pending.is_null();
                    Json outcome={{"kind","restore"},{"name",t.id},
                        {"size",0},{"offset",0},{"status",unresolved?"pending":"failed"},
                        {"message",unresolved?"导入中断，请保留本地副本并在主机核对":"导入已停止，未提交或已回滚"}};
                    queueReport(outbox,{{"id",protectionId},{"server",api.pin},{"device",deviceId},{"payload",outcome}});
                    if (online) syncReports();
                } catch (...) {}
            }
            try {if (exists(path)) erase(path);} catch (...) {}
            throw;
        }
        auto job=last();
        notice="已导入 v"+to_string(job.at("version").get<int>())+"，导入前进度在 v"+
            to_string(job.at("pointVersion").get<int>())+"。在版本历史按 X 可撤销。";
        try {syncReports();} catch (...) {notice+=" 结果尚未上报。";}
        try {
            erase(path);
            if (!before.is_null() && field(before,"op")!=field(job,"op")) {
                auto old=home+"/"+objectId(field(before,"op"))+".original.zip";
                if (exists(old) && fileHash(old)==field(before,"zipHash")) erase(old);
            }
        } catch (...) {notice+=" 临时文件待清理。";}
        try {free=sdFree();} catch (...) {notice+=" SD 余量暂不可用。";}
        try {loadSaves();} catch (...) {online=false;status="离线";}
    });
    go(Home);
}
void App::recover(bool allow) {
    idle();
    require(!pending.is_null(),"没有中断的导入");
    auto info=pending.at("target");
    for (const auto& owner:device.users) for (const auto& g:device.games) {
        if (owner.key!=field(info,"userId") || g.id!=field(info,"titleId")) continue;
        auto t=g.target(owner,field(info,"profileId"),field(info,"server"));
        Restore r{home,t,mountSave(t,owner)};
        r.onResult=[this](const Json& job,const string& state){report(job,state);};
        if (!allow) focus={{"user",owner.name},{"title",g.title},{"save",g.id},{"op",pending.at("op")}};
        else {
            require(field(focus,"op")==field(pending,"op") && hexId(field(focus,"reviewed")),
                    "恢复记录已变化，请返回任务页重新核对");
            r.reviewed=field(focus,"reviewed");
        }
        work("正在离线核对本机进度",[&]{
            require(r.pending().latest()==pending,"恢复记录已变化，请重启客户端重新核对");
            try {notice=r.resolve(allow);}
            catch (...) {
                if (!allow && !r.reviewed.empty()) focus["reviewed"]=r.reviewed;
                throw;
            }
            pending=r.pending().latest();
            nextCheck=0;
        });
        go(Tasks);
        return;
    }
    throw std::runtime_error("找不到原用户或游戏。请保留 switch/switch-vault 中的本地恢复副本");
}
}
