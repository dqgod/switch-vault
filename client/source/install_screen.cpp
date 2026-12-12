#include "app.hpp"
#include <optional>
namespace sv {
std::optional<InstallReport> reviewInterruptedSd(const Api&,const Json&,const User&,const Json&,const InstallProgress&);
void App::installationProgress(const string& text,Count n,Count total){
    std::lock_guard<std::mutex> guard(installMutex);
    phase=text;
    phaseOffset=n;
    phaseTotal=total;
}
void App::checkGame(){
    idle();requireOnline();
    require(pending.is_null(),"请先处理未完成的存档恢复");
    // 详情页的兼容性检查永远不接管中断任务。重入只由任务页显式触发。
    require(interrupted.is_null(),"请先在任务页核对上次安装");
    auto owner=user();
    work("核对系统、安装清单和可用空间",[&]{
        auto plan=api.installIndex(focus);
        auto cached=plan.cached(home);
        auto peak=2*plan.installedSize+256*MiB-cached;
        auto report=inspectInstall(plan.title,owner.uid,plan.version,peak);
        const bool verify=report.canVerify();
        bool ready=report.canStage() && !plan.requiresRightsCheck && report.systemVersion &&
                   !report.rightsError && report.rights!=InstallRights::OtherUser &&
                   report.rights!=InstallRights::Unknown;
        string reason=report.reason();
        if(!report.present() && plan.requiresRightsCheck) reason="包含授权票据，暂不能确认启动资格。只支持下载。";
        if(ready)reason="实验功能。仅在你有权使用该本体时继续。系统若检测到需要数字授权，将停止登记。";
        if(!transfer.job.is_null() && (!transfer.job.contains("plan") ||
            field(transfer.job,"id")!=plan.gameId || field(transfer.job,"installUser")!=owner.key ||
            field(transfer.job,"server")!=api.pin || field(transfer.job,"device")!=hash(api.token) ||
            transfer.job.at("plan")!=plan.snapshot)){
            ready=false;
            if(!plan.requiresRightsCheck && !report.present())reason="请先在任务页处理其他下载或暂存，再重新检查。";
        }
        if(verify) reason="本体已存在，长按只进行系统内容校验，不重新安装。";
        review={{"index",plan.snapshot},{"owner",owner.key},{"name",owner.name},
                {"title",report.titleLine()},{"system",report.systemLine()},{"rights",report.rightsLine()},
                {"storage",report.storageLine()},{"reason",reason},{"peak",peak},{"verify",verify},{"ready",ready}};
    });
    go(InstallReview);
}
void App::confirmInstallation(){
    idle();requireOnline();
    auto owner=user();
    require(field(review,"owner")==owner.key,"用户已变化，请重新检查");
    if(review.value("verify",false)){executeInstallation(true);return;}
    require(review.value("ready",false),field(review,"reason"));
    require(pending.is_null() && interrupted.is_null(),"请先核对未完成任务");
    auto plan=ContentPlan::parse(review.at("index"),focus);
    require(!plan.requiresRightsCheck,"当前无法核验该包启动授权，未开始安装");
    if(transfer.job.contains("plan") && transfer.job.value("verifiedLocal",false)){
        require(plan.snapshot==transfer.job.at("plan"),"安装内容已改变，请重新下载");
        executeInstallation(false);
        return;
    }
    transfer.stage(api,focus,plan,owner.key);
    go(Tasks);
    installIntent=true;
}
void App::executeInstallation(bool verifyOnly){
    idle();requireOnline();
    require(pending.is_null(),"请先核对中断的存档恢复");
    require(installationRecord().latest()==interrupted,"安装记录已变化，请保留数据并重新启动客户端");
    auto account=user();
    const bool retry=!interrupted.is_null();
    auto job=verifyOnly && !retry ? focus : transfer.job;
    const auto saved=config.latest();
    require(!api.token.empty() && hexId(api.pin) && field(saved,"pin")==api.pin &&
            field(saved,"deviceId")==deviceId && field(saved,"token")==api.token,
            "设备凭据已变化，请先重新连接");
    if(retry){
        require(verifyOnly && field(interrupted,"user")==account.key && field(job,"installUser")==account.key &&
                field(interrupted,"server")==api.pin && field(interrupted,"device")==hash(api.token) &&
                field(interrupted,"deviceId")==deviceId && field(interrupted,"download")==field(job,"task") &&
                field(interrupted,"task")==field(job,"installOperation") &&
                field(interrupted,"titleId")==field(job,"titleId") &&
                interrupted.at("version")==job.at("contentVersion") &&
                field(interrupted,"planHash")==hash(job.at("plan").dump()) &&
                field(interrupted,"game")==field(job,"id") && field(interrupted,"identity")==field(job,"sha256"),
                "请保留记录，切回原始账户、服务器与任务后核实");
    }
    auto id=field(job,"titleId");
    require(hexId(id,16),"无法核实游戏标识");
    auto app=std::stoull(id,nullptr,16);
    auto version=job.at("contentVersion").get<uint32_t>();
    const auto task=retry?objectId(field(interrupted,"task")):operation();
    bool reportDeferred=false;
    auto reportStatus=[&](const string& status,const string& result) noexcept {
      try {
        Json data={{"kind","install"},{"name",singleLine(field(job,"title"),100)},{"size",0},
                   {"offset",0},{"status",status},{"gameId",field(job,"id")},{"message",singleLine(result,210)}};
        try{
            if(!online)throw std::runtime_error("离线");
            api.request("PUT","/device-tasks/"+task,data);
        }catch(...){
            auto q=outbox.latest();if(q.is_null())q=Json::array();
            q.push_back({{"id",task},{"server",api.pin},{"device",deviceId},{"payload",data}});outbox.put(q);
        }
      }catch(...){reportDeferred=true;}
    };
    bool succeeded=false;
    try{
        work(verifyOnly?"正在核实系统记录":"准备安装本体",[&]{
            InstallReport result;
            if(retry){
                // 重入仅允许实时授权后的只读检查，绝不重放注册。
                auto checked=reviewInterruptedSd(api,job,account,interrupted,
                    [&](const string& label,Count n,Count total){installationProgress(label,n,total);});
                if(!checked) {
                    interrupted=installationRecord().latest();
                    notice="确认上次登记前已中断，系统无残留。已解除锁定，缓存保留，可重新检查安装。";
                    reportStatus("failed","登记前中断，已核实无占位和已注册内容");
                    return;
                }
                result=*checked;
            }else if(verifyOnly){
                const auto active=api.installIndex(job);
                require(active.snapshot==review.at("index") && active.title==app && active.version==version,
                        "游戏或授权已变化，请重新检查");
                reportStatus("checking","正在核对系统内容");
                result=verifyInstalled(app,account.uid,version,[&](Count n,Count total){
                    installationProgress("正在核实系统记录",n,total);
                });
            }else{
                requireOnline();
                require(pending.is_null() && interrupted.is_null(),"存在未完成的操作");
                const auto plan=ContentPlan::parse(job.at("plan"),job);
                require(!plan.requiresRightsCheck && job.at("verifiedLocal")==true &&
                        field(job,"installUser")==account.key && transfer.index.latest()==job &&
                        field(job,"server")==api.pin && field(job,"device")==hash(api.token),
                        "票据要求、用户或任务变化，请重新检查");
                // 下载日志与安装日志双向绑定两个独立任务编号。
                job["installOperation"]=task;
                transfer.index.put(job);
                transfer.job=job;
                reportStatus("checking","正在准备安装");
                result=installSd(api,job,account,[&](const string& label,Count n,Count total){
                    installationProgress(label,n,total);
                },task);
            }
            succeeded=result.verified();
            interrupted=installationRecord().latest();
            const string label=result.verificationLine();
            bool failed=result.verification==InstallVerification::Failed;
            reportStatus(succeeded?"done":failed?"failed":"pending",label);
            notice=label;
            if(succeeded && !verifyOnly)notice="已安装并通过系统版本、介质和内容核验。请从主菜单启动测试。";
            if(succeeded && (!verifyOnly || retry)){
                try{
                    if(retry) {
                        const auto plan=ContentPlan::parse(job.at("plan"),job);
                        for(const auto& part:plan.parts) plan.segments(home,part).verify([](Count){});
                        transfer.job["verifiedLocal"]=true;
                    }
                    transfer.completeInstall();
                }catch(...){notice+=" 请在任务页清理遗留分段。";}
            }
        });
    }catch(const std::exception& e){
        installationProgress("",0,0);
        interrupted=installationRecord().latest();
        // 身份验证未完成时不能使用旧任务编号写入服务器记录。
        if(!retry)reportStatus(interrupted.is_null()?"failed":"pending",e.what());
        throw;
    }
    installationProgress("",0,0);
    go(Tasks);
    if(reportDeferred)notice+=" 部分任务状态未能上报。";
    if(succeeded && device.ns){
        auto current=checkInstalled(app);
        auto it=std::find_if(device.games.begin(),device.games.end(),[&](const Game& g){return g.app==app;});
        if(it!=device.games.end()) it->installed=current;
        else if(current.known && current.installed && current.sd && current.version==version){
            Game added{};
            added.app=app;
            added.id=id;
            added.title=singleLine(field(job,"title",id));
            added.installed=current;
            device.games.push_back(std::move(added));
        }
        if(!current.known || !current.installed || !current.sd || current.version!=version)
            notice="主机状态在校验后发生变化，请重新检查本体版本和存储位置。";
        try {free=sdFree();} catch (...) {notice+=" SD 卡余量暂时不可用。";}
    }
}
}
