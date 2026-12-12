#include "install_transaction.hpp"
namespace sv {
void InstallTransaction::run(InstallBackend& backend,const InstallGuard& checkSource,
                             const InstallProgress& changed) const {
    require(!plan.requiresRightsCheck,"此包依赖授权票据，目前不能验证启动许可。未安装。");
    require(!plan.parts.empty() && plan.parts.front().type==0 && plan.cached(directory)==plan.installedSize,
            "缺少完整安装内容，请重新下载");
    const auto total=plan.installedSize;
    const auto margin=256*MiB;
    // 网络与磁盘失败都必须发生在不可逆登记阶段之前。
    Count scanned=0;
    for(const auto& part:plan.parts){
        plan.segments(directory,part).verify([&](Count n){ changed("校验暂存内容",scanned+n,total); });
        scanned+=part.size;
    }
    checkSource();
    auto system=backend.preflight(total+margin);
    require(system!=0,"无法确认本机系统版本");
    bool committing=false;
    try {
        Count copied=0;
        Bytes record;
        for(size_t i=0;i<plan.parts.size();i++){
            auto& item=plan.parts.at(i);
            changed("准备 SD 临时内容",copied,total);
            backend.begin(i);
            plan.copyCached(directory,item,[&](const ContentPart&,Count offset,const string& bytes){
                backend.append(i,offset,bytes);
                copied+=bytes.size();
                changed("写入 SD 临时内容",copied,total);
            });
            backend.seal(i);
            if(!i) record=plan.databaseEntry(backend.systemMetadata(),system);
        }
        checkSource();
        require(backend.preflight(margin)==system,"安装前主机状态有变，停止提交");
        changed("注册本体内容",0,total);
        committing=true;
        Count committed=0;
        for(size_t i=0;i<plan.parts.size();i++){
            backend.publish(i);
            committed+=plan.parts[i].size;
            changed("注册本体内容",committed,total);
        }
        changed("提交内容元数据",total,total);
        backend.commitMeta(record);
        changed("登记本机应用",total,total);
        backend.announce();
    }catch(const std::exception& error){
        const bool temporaryCleared=backend.rollbackTemporary();
        if (committing || !temporaryCleared)
            throw std::runtime_error(string("登记结果待核实，已锁定重试。请保留现场。")+error.what());
        throw;
    }
}
}
