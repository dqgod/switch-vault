#include "transfer.hpp"
#include "reports.hpp"

namespace sv {
void Worker::run(void* ptr) {
    auto& self=*static_cast<Worker*>(ptr);
    try { self.action(); }
    catch (...) { self.error=std::current_exception(); }
    self.done.store(true);
}
Worker::~Worker() { if (active) try { join(); } catch (...) {} }
void Worker::start(std::function<void()> action_) {
    require(!active,"另一个任务仍在进行中");
    error=nullptr;done.store(false);action=std::move(action_);
    check(threadCreate(&thread,run,this,nullptr,1024*1024,0x2c,-2),"创建任务线程失败");
    auto rc=threadStart(&thread);
    if (R_FAILED(rc)) threadClose(&thread);
    check(rc,"启动任务失败");
    active=true;
}
void Worker::join() {
    if (!active) return;
    threadWaitForExit(&thread);
    threadClose(&thread);
    active=false;
    action={};
    if (error) std::rethrow_exception(error);
}
namespace {
struct Paused {};
}

Segments Transfer::files() const {
    require(!job.contains("plan"),"安装暂存任务没有原包分片");
    return {home,job.at("size").get<Count>(),field(job,"sha256")};
}
Count Transfer::total() const {
    if (job.is_null()) return 0;
    if (job.contains("plan")) return job.at("plan").at("installedSize").get<Count>();
    return job.at("size").get<Count>();
}
void Transfer::load() {
    require(!worker.active,"任务进行中");
    auto saved=index.latest();
    if (saved.is_null()) return;
    if (saved.contains("plan")) {
        require(hexId(field(saved,"installUser")),"安装用户记录无效，已保留缓存");
        const auto plan=ContentPlan::parse(saved.at("plan"),saved);
        bytes=plan.cached(home);
        // An earlier session's proof cannot authorize a write after a restart.
        saved["verifiedLocal"]=false;
    } else {
        Segments raw{home,saved.at("size").get<Count>(),field(saved,"sha256")};
        require(raw.total && raw.total<=1024*GiB && hexId(raw.expected),"下载记录无效");
        bytes=raw.offset();
        if (bytes!=raw.total) saved["verifiedLocal"]=false;
    }
    job=std::move(saved);
}
void Transfer::report(const Api& api,const string& state,const string& message) {
    try {
        if (api.pin!=field(job,"server") || hash(api.token)!=field(job,"device")) return;
        const auto name=field(job,"title")+(job.contains("plan")?" · 安装暂存":"");
        const Json payload={{"kind","download"},{"name",singleLine(name,128)},{"size",total()},
           {"offset",bytes.load()},{"speed",speed.load()},{"status",state},
           {"gameId",field(job,"id")},{"message",singleLine(message,240)}};
        // 高位记录持久化的重试次数，低位按本轮发送顺序增长，末位专留取消。
        const Count seq=(job.value("reportCycle",Count(0))<<32) +
                        (state=="canceled"?Count(0xffffffff):++reportCount);
        const Json item={{"id",job.at("task")},{"server",api.pin},{"credential",job.at("device")},
                         {"payload",payload},{"sequence",seq}};
        const bool checkpoint=state!="active" && state!="checking";
        Journal outbox(home+"/reports");
        bool queued=false;
        if (checkpoint) {
            try { queueReport(outbox,item); queued=true; }
            catch (...) {} // SD 记录失败时仍尝试当场上报，保留下载结果。
        }
        api.request("PUT",reportPath(item),payload);
        if (queued) {
            auto queue=outbox.latest();
            auto it=std::find(queue.begin(),queue.end(),item);
            if (it!=queue.end()) {queue.erase(it);outbox.put(queue);}
        }
    } catch (...) {}
}
void Transfer::start(const Api& api,const Json& game) {
    begin(api,game,nullptr,"");
}
void Transfer::stage(const Api& api,const Json& game,const ContentPlan& plan,const string& user) {
    require(hexId(user),"请先选择本机用户");
    auto validated=ContentPlan::parse(plan.snapshot,game);
    begin(api,game,&validated,user);
}
void Transfer::begin(const Api& api,const Json& game,const ContentPlan* plan,const string& user) {
    require(!worker.active,"请先暂停当前下载");
    require(hexId(api.pin) && !api.token.empty(),"请先连接已配对的服务器");
    require(game.at("published")==true && game.at("verified")==true &&
            game.value("available",true) && hexId(field(game,"sha256")) &&
            hexId(field(game,"id"),32) && hexId(field(game,"titleId"),16),"此包未通过服务器校验");
    bool fresh=job.is_null();
    if (!fresh) {
        require(job.contains("plan")==bool(plan),plan?
                "已保留原包任务，请先在任务页取消或清理原包缓存":
                "已保留安装暂存，请先在任务页继续或取消安装任务");
        require(field(job,"server")==api.pin && field(job,"device")==hash(api.token) &&
                field(job,"id")==field(game,"id") && field(job,"sha256")==field(game,"sha256") &&
                field(job,"titleId")==field(game,"titleId") && job.at("size")==game.at("size"),
                "服务器、授权或游戏已变化，请在任务页处理原任务");
        if (plan) {
            require(field(job,"installUser")==user,"请切回开始安装时的本机用户");
            require(job.at("plan")==plan->snapshot,"服务器安装清单已变化，已保留原任务");
        }
    }

    const auto size=plan?plan->installedSize:game.at("size").get<Count>();
    const auto cached=plan?plan->cached(home):Segments{home,size,field(game,"sha256")}.offset();
    checkCapacity(sdFree(),size,cached);
    dir(home);
    // The remote game object must not be able to supply local task state.
    Json next=game;
    next.erase("plan");
    next.erase("installUser");
    if (plan) {
        next["plan"]=plan->snapshot;
        next["installUser"]=user;
    }
    next["task"]=fresh?operation():objectId(field(job,"task"));
    Count cycle=fresh?0:job.value("reportCycle",Count(0));
    require(cycle<0x7fffffff,"任务重试次数异常，请核对下载记录");
    next["reportCycle"]=cycle+1;
    reportCount=0;
    next["server"]=api.pin;
    next["device"]=hash(api.token);
    next["verifiedLocal"]=false;
    index.put(next);
    job=std::move(next);
    bytes=cached;speed=0;checked=0;pause=false;checking=false;verified=false;
    worker.start([this,api]{
        try { download(api); }
        catch (const Paused&) {
            speed=0;
            report(api,"paused","已保留本机缓存");
        }
        catch (const std::exception& e) {
            speed=0;
            report(api,"failed",e.what());
            throw;
        }
    });
}
void Transfer::download(const Api& api) {
    const bool staging=job.contains("plan");
    const Count size=total();
    const auto interrupt=[&]{ if (pause.load()) throw Paused{}; };
    interrupt();
    ContentPlan plan{};
    if (staging) {
        // Always contact the server, including for a completely cached title.
        plan=api.installIndex(job);
        require(plan.snapshot==job.at("plan"),"安装清单发生变化，请重新选择游戏");
        interrupt();
        dir(plan.directory(home));
        require(plan.cached(home)==bytes.load(),"暂存内容已变化，请重新检查断点");
    }
    const Count start=nowMs(),begin=bytes.load();
    Count last=start;
    report(api,"active");
    const auto receive=[&](Segments data,const ContentPart* part) {
        Count offset=data.offset();
        while (offset<data.total) {
            interrupt();
            // Restore alignment after a short write so subsequent requests
            // follow the server's contiguous, bounded solid-NCZ stream.
            const Count len=std::min({data.requestSize-offset%data.requestSize,
                data.partSize-offset%data.partSize,data.total-offset});
            const Count stored=bytes.load();
            require(stored<=size && len<=size-stored,"分段进度与清单不一致");
            checkCapacity(sdFree(),size,stored);
            auto chunk=part?api.contentRange(plan,*part,offset,len):api.range(job,offset,len);
            require(chunk.size()==len,"分段长度错误，已停止追加");
            data.append(offset,chunk);
            offset+=len;
            bytes=stored+len;
            const Count now=nowMs();
            speed=(stored+len-begin)*1000/std::max<Count>(1,now-start);
            if (now-last>=5000) { report(api,"active");last=now; }
        }
    };
    if (staging) {
        for (const auto& part:plan.parts) {
            interrupt();
            receive(plan.segments(home,part),&part);
        }
    } else receive(files(),nullptr);

    speed=0;
    interrupt();
    require(bytes==size,"尚未收齐全部文件");
    checking=true;
    report(api,"checking");
    Count base=0;
    const auto verify=[&](const Segments& data) {
        interrupt();
        data.verify([&](Count n){
            interrupt();
            require(n<=data.total && base+n<=size,"校验期间文件大小已变化");
            checked=base+n;
        });
        base+=data.total;
    };
    if (staging) {
        for (const auto& part:plan.parts) verify(plan.segments(home,part));
        interrupt();
        require(api.installIndex(job).snapshot==plan.snapshot,"上架内容或权限发生变化，暂存不可安装");
        checkCapacity(sdFree(),size,size);
    } else {
        verify(files());
        api.range(job,0,1);
    }
    interrupt();
    require(base==size && checked==size,"校验结果不完整");
    verified=true;
    report(api,"done",staging?"安装内容已暂存并校验，未安装":"下载并校验完成，未安装");
}
void Transfer::finish() {
    require(worker.active,"没有正在执行的任务");
    try { worker.join(); }
    catch (...) {
        speed=0;checking=false;verified=false;
        throw;
    }
    checking=false;
    Json next=job;
    next["verifiedLocal"]=verified;
    index.put(next);
    job=std::move(next);
}
void Transfer::clear() {
    index.put(nullptr);
    job=nullptr;
    bytes=0;speed=0;checked=0;
    checking=false;pause=false;verified=false;
}
void Transfer::cancel(const Api& api) {
    require(!worker.active && !job.is_null(),"请先暂停任务");
    if (job.contains("plan")) ContentPlan::parse(job.at("plan"),job).discard(home);
    else files().cancel();
    report(api,"canceled");
    clear();
}
void Transfer::completeInstall() {
    require(!worker.active && job.contains("plan") && job.value("verifiedLocal",false),
            "没有已校验的安装暂存任务");
    ContentPlan::parse(job.at("plan"),job).discard(home);
    clear();
}
string Transfer::status() const {
    if (job.is_null()) return "暂无下载任务";
    bool staging=job.contains("plan");
    if (worker.active) {
        if (pause) return "正在保留断点";
        if (checking) return staging?"正在逐项核对 SHA-256":"正在计算 SHA-256";
        return staging?"正在暂存安装内容":"正在下载";
    }
    if (job.value("verifiedLocal",false))
        return staging?"安装内容已核对  ·  未安装":"完整性已核对  ·  未安装";
    return staging?"已保留安装暂存，继续时会重新核对":"已保留断点，可继续或取消";
}
Transfer::~Transfer() {
    pause=true;
    if (worker.active) try {worker.join();} catch (...) {}
}
}
