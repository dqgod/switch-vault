// S3-04，仅供 offline_recovery.py 在隔离目录启动。链接正式的恢复、双槽记录和 ZIP 实现。
#include "engine.hpp"
#define NOMINMAX
#include <windows.h>
#include <filesystem>
#include <iostream>

using namespace sv;

namespace {
const string titleId="0100123456789000";
Target account() {
    return {hash("synthetic-user"),"player",titleId,"隔离测试","1.0","0000000000000001",hash("synthetic-vault")};
}
Json version(const string& path,bool protection) {
    return {{"profileId","player"},{"titleId",titleId},{"saveType","account"},
            {"id",protection?"point":"source"},{"version",protection?8:3},{"protected",protection},
            {"available",true},{"deleted",false},{"size",length(path)},{"archiveSha256",fileHash(path)}};
}
[[noreturn]] void waitForKill(const string& stage) {
    auto job=Journal("state/pending").latest();
    require(job.at("target")==account().key() && job.at("point")=="point" && job.at("pointVersion")==8,
            "中断前未写入完整的恢复任务");
    auto path="state/"+objectId(field(job,"op"))+".original.zip";
    require(fileHash(path)==job.at("zipHash") && inspect(path,titleId).identity()==job.at("before"),
            "中断前恢复副本无效");
    auto actual=scan("save").identity();
    require((actual==job.at("before"))==(stage=="before") && (actual==job.at("after"))==(stage=="after"),
            "未到达指定中断阶段");
    // 先关闭标记文件再公布就绪。父进程据 PID 确认后通过进程句柄强制终止本进程。
    auto data=Json{{"pid",GetCurrentProcessId()},{"stage",stage},{"op",job.at("op")}}.dump();
    File f("ready.tmp","wb");
    f.write(data.data(),data.size());
    f.close();
    renameFile("ready.tmp","ready.json");
    Sleep(60000);
    throw std::runtime_error("未在约定时间内收到父进程中断");
}

void startImport(const string& stage) {
    require(!exists("state") && !exists("incoming.zip"),"拒绝在非空现场启动导入");
    dir("state");
    auto before=scan("save"),next=scan("source");
    pack("source","incoming.zip",next,next.manifest(titleId,"1.0","合成目标"));
    int writes=0,protectedCount=0;
    Restore r{"state",account(),[&](Access access,Action action) {
        if (access!=Access::Write) {
            action("save",MiB);
            return;
        }
        require(++writes==1 && protectedCount==1,"写入顺序不正确");
        if (stage=="before") waitForKill(stage);
        if (stage=="partial") {
            // Windows 只允许其他句柄读取此文件。生产 replace 按路径逆序移除文件，
            // 因而先移除 z-last，再被锁定的 progress.bin 拦下。停在异常传到自动回滚前。
            const auto lock=CreateFileW(L"save/slot/progress.bin",GENERIC_READ,FILE_SHARE_READ,
                                        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            require(lock!=INVALID_HANDLE_VALUE,"无法锁定隔离文件");
            try { action("save",MiB); }
            catch (const std::exception&) {
                CloseHandle(lock);
                require(!exists("save/z-last") && exists("save/slot/progress.bin"),
                        "没有观察到预期的部分写入状态");
                waitForKill(stage);
            }
            CloseHandle(lock);
            throw std::runtime_error("文件锁没有阻止删除");
        }
        require(stage=="after","中断阶段无效");
        action("save",MiB);
        waitForKill(stage);
    }};
    r.run(version("incoming.zip",false),"incoming.zip",GiB,[&](const string& op,const string& path) {
        // 无服务器、无网络。只在实际导出的 ZIP 与原始目录相同后返回合成保护点回执。
        require(++protectedCount==1 && !writes && path=="state/"+op+".original.zip" &&
                inspect(path,titleId).nodes==before.nodes,"保护点内容或顺序错误");
        return version(path,true);
    });
    throw std::runtime_error("未发生预期进程中断");
}

template<class F> void mustBlock(F fn,const string& why) {
    try { fn(); }
    catch (const std::runtime_error& e) {
        require(string(e.what()).find(why)!=string::npos,"意外的拒绝原因 "+string(e.what()));
        return;
    }
    throw std::runtime_error("未拦截 "+why);
}
void restart(const string& stage,const string& mode) {
    require(!exists("incoming.zip") && !exists("source"),"离线子进程不应依赖导入源");
    int writes=0;
    const bool rollback=stage=="partial" && mode=="resolve";
    Restore r{"state",account(),[&](Access access,Action action) {
        if (access==Access::Write) require(++writes==1 && rollback,"出现未经确认的写入");
        else require(access==Access::Inspect,"离线检查只允许读取本机进度");
        action("save",MiB);
    }};
    auto job=r.pending().latest();
    if (mode=="recheck") {
        require(job.is_null() && r.resolve(true)=="没有未完成的导入" && writes==0,"再次启动重复执行了恢复");
        auto last=r.last().latest();
        if (stage=="after")
            require(last.at("point")=="point" && last.at("pointVersion")==8 && last.at("source")=="source" &&
                    last.at("after")==scan("save").identity(),"完成的导入未保留准确的撤销记录");
        else require(last.is_null(),"未成功导入却生成了撤销记录");
        return;
    }
    require(job.at("target")==account().key() && job.at("source")=="source" && job.at("point")=="point" &&
            job.at("pointVersion")==8 && r.last().latest().is_null(),"新进程没有识别到中断现场");
    const auto actual=scan("save").identity();
    if (stage=="partial") {
        if (mode=="guard")
            mustBlock([&]{r.resolve(true);},"确认期间进度已改变");
        // 每个进程必须自行核对。上个进程看到的混合状态不能替代本次确认。
        mustBlock([&]{r.resolve(false);},"进度与两份记录均不同");
    }
    if (mode=="resolve") {
        auto result=r.resolve(rollback);
        const auto expected=stage=="after"?"已核实上次导入完整，恢复点 v8":
                            rollback?"已从 SD 卡恢复原档并重新核实":"原进度完整，未发生更改";
        require(result==expected && writes==(rollback?1:0) && r.pending().latest().is_null(),"恢复结果或写入次数不符");
        require(scan("save").identity()==job.at(stage=="after"?"after":"before"),"恢复后的目录摘要不符");
        require(r.last().latest()==(stage=="after"?job:Json(nullptr)),"撤销记录不符合实际结果");
        std::cout<<result<<std::endl;
        return;
    }
    require(stage=="partial","异常检查仅针对部分写入");
    if (mode=="guard") {
        auto other=r;
        other.target.user=hash("other-user");
        mustBlock([&]{other.resolve(true);},"请先切换");
        mustBlock([&]{r.run(nullptr,"incoming.zip",GiB,{});},"请先处理未完成的恢复任务");
        // 等待用户决定时游戏又写入了一份新进度。即使确认也必须先重新核对。
        const string path="save/new-progress",progress="saved after review";
        require(!exists(path),"测试进度已存在");
        File f(path,"wb");
        f.write(progress.data(),progress.size());
        f.close();
        const auto changed=scan("save").identity();
        require(changed!=actual,"未构造出不同的进度");
        mustBlock([&]{r.resolve(true);},"确认期间进度已改变");
        require(!writes && scan("save").identity()==changed && fileHash(path)==hash(progress) &&
                r.pending().latest()==job,"确认时覆盖了新进度或丢失了恢复任务");
        erase(path); // 只移除本分支自己增加的合成文件。
        std::cout<<"OK S3-04 未核对或核对后进度改变，均拦截回滚并保留新进度"<<std::endl;
    } else if (mode=="corrupt") {
        mustBlock([&]{r.resolve(true);},"本地恢复副本损坏");
    } else throw std::runtime_error("未知离线检查");
    require(writes==0 && scan("save").identity()==actual && r.pending().latest()==job &&
            r.last().latest().is_null(),"拒绝操作后现场被改变");
}
}

int main(int argc,char** argv) try {
    require(argc==4 && hexId(argv[1],32),"请通过 offline_recovery.py 启动");
    const string token=argv[1],stage=argv[2],mode=argv[3];
    require(std::filesystem::current_path().filename().u8string()=="case-"+token &&
            fileHash("scope")==hash(token),"隔离目录身份不符");
    require(stage=="before" || stage=="partial" || stage=="after","未知阶段");
    if (mode=="interrupt") startImport(stage);
    else restart(stage,mode);
    return 0;
} catch (const std::exception& e) {
    std::cerr<<"S3-04 FAIL "<<e.what()<<std::endl;
    return 1;
}
