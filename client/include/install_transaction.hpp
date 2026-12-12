#pragma once
#include "content_plan.hpp"
namespace sv {
// 仅用于单本体首次安装。Stage 创建本次临时对象，不得替换任何已注册的内容。
struct InstallBackend {
    virtual ~InstallBackend()=default;
    virtual uint32_t preflight(Count needed)=0;
    virtual void begin(size_t part)=0;
    virtual void append(size_t part,Count offset,const string& data)=0;
    virtual void seal(size_t part)=0;
    virtual Bytes systemMetadata()=0;
    virtual void publish(size_t part)=0;
    virtual void commitMeta(const Bytes& record)=0;
    virtual void announce()=0;
    virtual bool rollbackTemporary() noexcept=0;
};
using InstallProgress=std::function<void(const string&,Count,Count)>;
using InstallGuard=std::function<void()>;
struct InstallTransaction{
    ContentPlan plan;
    string directory;
    // 每次调用前均持久化当前阶段，不复用之前运行的确认。
    void run(InstallBackend& backend,const InstallGuard& checkSource,
             const InstallProgress& changed) const;
};
}
