#include "engine.hpp"

namespace sv {
InstallState installedState(bool supported,bool writeOk,const Installation& actual,uint32_t expected) {
    if (!supported) return InstallState::Unsupported;
    if (!writeOk) return InstallState::Failed;
    if (!actual.known || !actual.installed || !actual.sd || actual.version!=expected)
        return InstallState::Pending;
    return InstallState::Verified;
}
void checkCapacity(Count free,Count total,Count cached) {
    require(total && total<=1024*GiB && cached<=total,"安装包长度异常");
    auto required=total*2-cached+256*MiB;
    require(free>=required,"SD 卡空间不足，还需要 "+human(required>free ? required-free : 0));
}
void checkRange(int status,const string& range,const string& etag,Count from,Count len,Count total,const string& sha) {
    require(status==206 && from<total && len && len<=total-from && hexId(sha) &&
            etag=="\""+sha+"\"" &&
            range=="bytes "+to_string(from)+"-"+to_string(from+len-1)+"/"+to_string(total),
            "游戏已更改或返回了错误的区间，下载已停止");
}
string Segments::part(Count i) const {
    require(hexId(expected) && total && total<=1024*GiB && i<=(total-1)/partSize,"游戏任务信息无效");
    return root+"/"+expected+"."+to_string(i)+".part";
}
Count Segments::offset() const {
    Count n=0;
    while (n<total) {
        string path=part(n/partSize);
        if (!exists(path)) break;
        auto size=length(path);
        require(size<=std::min(total-n,partSize),"分段文件超长，需取消后重试");
        n+=size;
        if (size!=partSize) break;
    }
    return n;
}
void Segments::append(Count from,const string& bytes) {
    require(!bytes.empty() && from<total && bytes.size()<=total-from &&
            bytes.size()<=partSize-from%partSize,"分段终点错误");
    auto file=part(from/partSize);
    require((exists(file)?length(file):0)==from%partSize,"本地断点已更改");
    File f(file,"ab");
    f.write(bytes.data(),bytes.size());
    f.flush();
    f.close();
}
void Segments::verify(const std::function<void(Count)>& progress) const {
    require(offset()==total,"安装包尚未收齐");
    Sha h;
    Bytes buf(128*1024);
    Count read=0;
    for (Count start=0;start<total;start+=partSize) {
        File f(part(start/partSize),"rb");
        while (auto n=f.read(buf.data(),buf.size())) {
            h.update(buf.data(),n);
            read+=n;
            if (read%(4*MiB)==0 || read==total) progress(read);
        }
    }
    require(read==total && h.finish()==expected,"整包 SHA-256 校验失败，取消任务并重新下载");
}
void Segments::cancel() const {
    for (Count n=0;n<total;n+=partSize) {
        string path=part(n/partSize);
        if (exists(path)) erase(path);
    }
}

Json Target::key() const {
    require(hexId(user) && hexId(id,16) && hexId(saveDataId,16) && hexId(server),"存档对象无效");
    return {{"userId",user},{"profileId",objectId(profile)},{"titleId",id},
            {"saveDataId",saveDataId},{"server",server}};
}
Journal Restore::last() const {
    return Journal(home+"/last-"+hash(target.key().dump()));
}
string Restore::compare(const Json& selected,const string& incoming) const {
    require(pending().latest().is_null(),"请先核对未完成的恢复任务");
    const auto identity=target.key();
    require(selected.at("profileId")==identity.at("profileId") && selected.at("titleId")==identity.at("titleId") &&
            selected.at("saveType")=="account" && selected.at("available")==true && selected.at("deleted")==false,
            "存档与当前玩家、游戏或类型不匹配，或该版本不可用");
    require(lower(target.id)!="010000000000f000","合成测试档仅限隔离环境");
    const auto source=objectId(field(selected,"id"));
    require(!selected.contains("saveId") || field(selected,"saveId")==source,"存档版本标识不一致");
    const auto& version=selected.at("version");
    require(version.is_number_integer() && version>0,"存档版本号无效");
    const auto sha=field(selected,"archiveSha256");
    auto size=length(incoming);
    require(size && size<=maxZip && selected.at("size").is_number_integer() && selected.at("size")==size &&
            hexId(sha) && fileHash(incoming)==sha,"下载的 ZIP 长度或 SHA-256 不符");
    const auto archive=inspect(incoming,target.id);
    Tree local;
    Count quota=0;
    bool entered=false;
    auto read=[&](const string& root,Count capacity) {
        entered=true;
        quota=capacity;
        local=scan(root);
    };
    try {
        mount(Access::Preflight,read);
    } catch (const std::runtime_error& e) {
        // 只处理设备层明确的配额查询失败。身份不匹配、读取、挂载及卸载出错必须原样上抛。
        if (entered || string(e.what()).rfind("无法读取目标存档配额，已停止导入",0)!=0) throw;
        mount(Access::Inspect,[&](const string& root,Count){read(root,0);});
    }
    require(entered && !local.nodes.empty(),"未能读取本机进度，请在游戏内保存一次");
    require(pending().latest().is_null() && target.key()==identity,"目标或恢复任务发生变化，已停止比对");
    auto files=[](const Tree& tree){
        return std::count_if(tree.nodes.begin(),tree.nodes.end(),[](const auto& n){return !n.second.folder();});
    };
    string message="与存档 v"+version.dump()+(local.nodes==archive.nodes?" 完全一致":" 不一致");
    message+="\n本机 "+to_string(files(local))+" 个文件，备份 "+to_string(files(archive))+" 个文件。";
    if (!quota) message+="\n无法确认配额，不能据此导入。";
    else if (archive.bytes>quota) message+="\n目标配额不足，还差 "+human(archive.bytes-quota)+"。";
    else message+="\n文件总量未超出配额 "+human(quota)+"。";
    return message+"仅比对，未写入。";
}
Tree Restore::current() {
    Tree t;
    mount(Access::Inspect,[&](const string& root,Count){ t=scan(root); });
    return t;
}
void Restore::write(const string& path,const Tree& next,const string& before,bool* started) {
    mount(Access::Write,[&](const string& root,Count capacity) {
        auto actual=scan(root);
        require(actual.identity()==before,"当前存档已变化，停止写入");
        require(capacity && next.bytes<=capacity,"目标存档容量不足或未确认");
        if (started) *started=true;
        replace(root,path,actual,next,target.id);
    });
    require(current().nodes==next.nodes,"提交后复核失败");
}
void Restore::completed(const Json& job) {
    last().put(job);
    finish(job,"done");
}
void Restore::finish(const Json& job,const string& state) {
    // 任务结果先写入本地补报队列，恢复记录最后清除。两者之间中断可安全重放。
    if (onResult) onResult(job,state);
    pending().put(nullptr);
}
void Restore::rollback(const Json& job,const string& reviewedIdentity) {
    require(job.at("target")==target.key(),"恢复对象已改变，请保留本地副本");
    auto path=home+"/"+objectId(field(job,"op"))+".original.zip";
    require(fileHash(path)==job.at("zipHash"),"本地恢复副本损坏，已锁定写入");
    auto original=inspect(path,target.id);
    require(original.identity()==job.at("before"),"恢复副本与任务不符");
    auto currentTree=current();
    require(reviewedIdentity.empty() || reviewedIdentity==currentTree.identity(),"确认期间进度已改变，请重新核对");
    if (currentTree.nodes!=original.nodes) write(path,original,currentTree.identity());
    finish(job,"failed");
}
string Restore::resolve(bool allowLocalRollback) {
    if (!allowLocalRollback) reviewed.clear();
    auto job=pending().latest();
    if (job.is_null()) return "没有未完成的导入";
    require(job.at("target")==target.key(),"请先切换到发生中断时的用户、游戏和档案");
    auto actual=current().identity();
    if (actual==job.at("after")) {
        completed(job);
        return "已核实上次导入完整，恢复点 v"+to_string(job.at("pointVersion").get<int>());
    }
    if (actual==job.at("before")) {
        finish(job,"failed");
        return "原进度完整，未发生更改";
    }
    if (!allowLocalRollback) {
        reviewed=actual;
        throw std::runtime_error("进度与两份记录均不同。请核对是否又玩过游戏，再决定是否离线回滚");
    }
    require(reviewed==actual,"确认期间进度已改变，请重新核对");
    rollback(job,reviewed);
    return "已从 SD 卡恢复原档并重新核实";
}
void Restore::run(const Json& selected,const string& incoming,Count free,const Protect& protect) {
    reviewed.clear();
    require(pending().latest().is_null(),"请先处理未完成的恢复任务");
    const auto key=target.key();
    require(selected.at("profileId")==target.profile && selected.at("titleId")==target.id &&
            selected.at("saveType")=="account" && selected.at("available")==true &&
            selected.at("deleted")==false,"源版本与目标用户、游戏或类型不匹配");
    require(lower(target.id)!="010000000000f000","合成测试档禁止写入");
    auto source=objectId(field(selected,"id"));
    require(!selected.contains("saveId") || field(selected,"saveId")==source,"存档版本标识不一致");
    require(selected.at("version").is_number_integer() && selected.at("version")>0,"存档版本号无效");
    require(length(incoming)<=maxZip && length(incoming)==selected.at("size") && fileHash(incoming)==selected.at("archiveSha256"),
            "下载的 ZIP 不完整或已损坏");
    auto next=inspect(incoming,target.id);
    // 保护副本已上传但响应丢失时，重试必须沿用相同操作号和完全相同的 ZIP。
    Journal receipt(home+"/protect-"+hash(key.dump()));
    const auto retry=receipt.latest();
    const auto previous=last().latest();
    string op,local,localDigest;
    Tree original;
    mount(Access::Preflight,[&](const string& root,Count capacity){
        require(capacity && next.bytes<=capacity,"目标存档容量不足或未确认");
        original=scan(root);
        require(!original.nodes.empty(),"此用户还没有本机进度，请先进入游戏保存一次");
        const auto identity=hash(Json::array({key,device,target.title,target.version,original.identity(),
                source,selected.at("version"),selected.at("archiveSha256")}).dump());
        if (field(retry,"identity")==identity && field(retry,"op")!=field(previous,"op")) {
            op=objectId(field(retry,"op"));
            local=home+"/"+op+".original.zip";
            localDigest=field(retry,"sha");
            require(exists(local) && hexId(localDigest) && fileHash(local)==localDigest &&
                    inspect(local,target.id).nodes==original.nodes,"上次保护副本异常，请保留现场，未写入");
            return;
        }
        require(free>=original.bytes+16*MiB,"无法保留本地恢复副本，请清理 SD 卡");
        op=operation();local=home+"/"+op+".original.zip";
        pack(root,local,original,original.manifest(target.id,target.version,"导入前自动备份"));
        localDigest=fileHash(local);
        receipt.put({{"identity",identity},{"op",op},{"sha",localDigest}});
    });
    require(!op.empty() && target.key()==key,"无法核实原进度或用户，未写入");
    // 自动备份必须是本次操作独立产生的可用版本，不能把导入目标当成恢复点。
    auto point=protect(op,local);
    require(point.at("protected")==true && point.at("profileId")==target.profile &&
            point.at("titleId")==target.id && point.at("saveType")=="account" && point.at("available")==true &&
            point.at("deleted")==false && point.at("archiveSha256")==localDigest &&
            point.at("size")==length(local) && point.at("id")!=selected.at("id") &&
            point.at("version").is_number_integer() && point.at("version")>selected.at("version"),
            "服务器未确认独立的自动备份，已停止写入");
    Json job={{"op",op},{"target",key},{"before",original.identity()},{"after",next.identity()},
              {"zipHash",localDigest},{"point",objectId(field(point,"id"))},{"pointVersion",point.at("version")},
              {"source",objectId(field(selected,"id"))},{"version",selected.at("version")},
              {"previous",field(previous,"point")}};
    require(target.key()==key && current().nodes==original.nodes && fileHash(local)==localDigest &&
            fileHash(incoming)==selected.at("archiveSha256") && pending().latest().is_null(),
            "备份后文件或任务已变化，已取消导入");
    // 两个槽都要记录这次操作。只损坏一份时不能退回上次已清空的状态。
    pending().put(job);
    pending().put(job);
    receipt.put(nullptr);
    bool started=false;
    try {
        write(incoming,next,original.identity(),&started);
    } catch (const std::exception& e) {
        if (!started) {
            finish(job,"failed");
            throw;
        }
        string reason=e.what();
        try { rollback(job); }
        catch (...) { throw std::runtime_error("回滚未完成，禁止继续写入。保留副本 "+local); }
        throw std::runtime_error("导入失败，已核实原档完整。"+reason);
    }
    completed(job);
}
}
