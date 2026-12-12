// G2-01。仅在隔离工作目录运行，sdmc: 由测试协调器映射到新建的 FAT32 卷。
// 四个阶段各用一个新进程。服务凭据只从标准输入读取，不进入参数或输出。
#include "transfer.hpp"
#include <csignal>
#include <iostream>
#include <sys/stat.h>
#include <sys/statvfs.h>

namespace sv {
void check(Result rc,const string& message) { require(!R_FAILED(rc),message); }
Count sdFree() {
    struct statvfs space{};
    require(::statvfs(home.c_str(),&space)==0 && space.f_frsize,"无法读取测试卷可用空间");
    return Count(space.f_bavail)*space.f_frsize;
}
}

using namespace sv;
namespace {
constexpr Count pauseAt=2*GiB+12*MiB;
bool regular(const string& name) {
    struct stat s{};
    return ::lstat(name.c_str(),&s)==0 && S_ISREG(s.st_mode) && s.st_nlink==1;
}
void checkParts(const Segments& data,Count offset) {
    require(offset<=data.total,"下载偏移超出总长度");
    for (Count pos=0;pos<data.total;pos+=Segments::partSize) {
        const auto name=data.part(pos/Segments::partSize);
        if (pos<offset) {
            const auto size=std::min(offset-pos,Segments::partSize);
            require(regular(name) && length(name)==size,"分段缺失、大小异常或类型不安全");
        } else require(!exists(name),"检测到断点以外的分段");
    }
    require(data.offset()==offset,"实测断点与报告的进度不一致");
}
void checkTask(const Transfer& t,const Api& api,const Json& game,Count expected) {
    const auto& job=t.job;
    require(!job.is_null() && !job.contains("plan") && hexId(field(job,"task"),32) &&
            field(job,"server")==api.pin && field(job,"device")==hash(api.token) &&
            job.at("id")==game.at("id") && job.at("titleId")==game.at("titleId") &&
            job.at("sha256")==game.at("sha256") && job.at("size")==game.at("size") &&
            t.bytes.load()==expected,"断点、游戏或设备不属于本次测试");
}
void verifyCleanup(Transfer& t,const Api& api,const Segments& data) {
    // 不能单凭上次记录的 verifiedLocal 认定本次内容仍然有效。
    Count checked=0;
    data.verify([&](Count n){checked=n;});
    require(checked==data.total,"新进程没有复核完整缓存");
    const string other=home+"/other.part",sentinel="unrelated FAT32 test data";
    require(!exists(other),"隔离目录已存在同名无关文件");
    {
        File f(other,"wbx");
        f.write(sentinel.data(),sentinel.size());
        f.flush();
        f.close();
    }
    const auto last=data.part((data.total-1)/Segments::partSize);
    require(regular(last),"末段不是独立文件");
    {
        File f(last,"r+b");
        unsigned char byte=0;
        require(!std::fseek(f.f,-1,SEEK_END) && f.read(&byte,1)==1,"末段读取失败");
        require(!std::fseek(f.f,-1,SEEK_END),"末段定位失败");
        byte^=1;
        f.write(&byte,1);
        f.flush();
        f.close();
    }
    checkParts(data,data.total);
    bool rejected=false;
    try { data.verify([](Count){}); }
    catch (const std::runtime_error& e) {
        if (string(e.what()).find("整包 SHA-256 校验失败")==string::npos) throw;
        rejected=true;
    }
    require(rejected,"正式校验器未拒绝同长度的单字节损坏");
    t.cancel(api);
    checkParts(data,0);
    Transfer reopened;
    reopened.load();
    require(t.job.is_null() && !t.bytes.load() && reopened.job.is_null() &&
            regular(other) && fileHash(other)==hash(sentinel),"取消后任务残留或无关文件被改变");
}

Json run(const Json& input) {
    require(regular("test-marker"),"当前目录没有隔离测试标记");
    const auto phase=field(input,"phase");
    require(phase=="pause" || phase=="denied" || phase=="resume" || phase=="verify","未知测试阶段");
    Api api{"127.0.0.1",input.at("port").get<int>(),field(input,"pin"),field(input,"token")};
    require(api.port>0 && api.port<=65535 && hexId(api.pin) && hexId(api.token),"回环测试会话无效");
    const auto& game=input.at("game");
    const auto initial=input.at("offset").get<Count>();
    const Segments data{home,game.at("size").get<Count>(),field(game,"sha256")};
    require(data.total>4*GiB && data.total<=1024*GiB && hexId(data.expected) &&
            hexId(field(game,"id"),32) && hexId(field(game,"titleId"),16),"需要大于 4 GiB 的合成游戏");
    if (phase=="pause") {
        dir("sdmc:/switch");
        dir(home);
        require(initial==0 && list(home).empty(),"首次下载只允许使用空的隔离目录");
    }
    checkParts(data,initial);
    Transfer t;
    t.load();
    if (phase!="pause") checkTask(t,api,game,initial);
    const string prior=field(t.job,"task");
    if (phase=="verify") {
        require(initial==data.total && t.job.value("verifiedLocal",false),"未加载到完成的下载记录");
        verifyCleanup(t,api,data);
        // offset 和 verified 表示人为破坏前，新进程在磁盘上实际重新读出的状态。
        return {{"phase",phase},{"offset",initial},{"verified",true},{"task",prior},
                {"damageRejected",true},{"scopedCleanup",true}};
    }
    if (phase!="pause")
        require(initial>=pauseAt && initial<data.total && !t.job.value("verifiedLocal",false),
                "没有加载到可继续的未完成断点");
    t.start(api,game);
    if (phase=="pause") {
        while (!t.worker.ended() && t.bytes.load()<pauseAt)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        t.pause.store(true);
    }
    bool denied=false;
    try { t.finish(); }
    catch (const std::runtime_error& e) {
        // 正式 Api 对 403 返回服务端中文提示；状态码可由协调器在本地服务端核对。
        if (phase!="denied" || string(e.what()).find("没有权限")==string::npos) throw;
        denied=true;
    }
    const Count offset=t.bytes.load();
    checkTask(t,api,game,offset);
    checkParts(data,offset);
    const auto task=field(t.job,"task");
    require((prior.empty() || prior==task) && !t.worker.active,"任务编号改变或工作线程未结束");
    const bool verified=t.job.value("verifiedLocal",false);
    if (phase=="pause")
        require(offset>=pauseAt && offset<data.total && !verified,"未成功暂停大文件下载");
    if (phase=="denied")
        require(denied && offset==initial && !verified,"下架对象未被拒绝或仍追加了数据");
    if (phase=="resume")
        require(offset==data.total && t.checked.load()==data.total && verified,"续传或整包校验失败");
    Transfer persisted;
    persisted.load();
    checkTask(persisted,api,game,offset);
    require(field(persisted.job,"task")==task && persisted.job.value("verifiedLocal",false)==verified,
            "持久化记录与下载结果不一致");
    return {{"phase",phase},{"offset",offset},{"verified",verified},{"task",task}};
}
}
int main() try {
    // Linux 断线由正式传输层按发送失败处理，避免写入已关闭的套接字导致进程被信号终止。
    std::signal(SIGPIPE,SIG_IGN);
    string line;
    require(bool(std::getline(std::cin,line)),"未收到测试指令");
    auto input=Json::parse(line,nullptr,false);
    require(input.is_object(),"测试指令格式无效");
    std::cout<<run(input).dump()<<std::endl;
    return 0;
} catch (const Json::exception&) {
    std::cerr<<"G2-01 测试参数或任务记录格式不符"<<std::endl;
    return 1;
} catch (const std::exception& e) {
    std::cerr<<"G2-01 "<<e.what()<<std::endl;
    return 1;
}
