#include "install_check.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#ifdef __SWITCH__
#include <malloc.h>
#endif

namespace sv {
namespace {
using std::string;
using std::to_string;
using U32=InstallReport::U32;
using U64=InstallReport::U64;
string resultCode(U32 rc) {
    if (!rc) return {};
    char text[16]{};
    std::snprintf(text,sizeof text," (0x%08X)",unsigned(rc));
    return text;
}
string medium(InstallMedia media) {
    switch (media) {
        case InstallMedia::SdCard:return "SD 卡";
        case InstallMedia::BuiltIn:return "主机存储";
        case InstallMedia::GameCard:return "游戏卡";
        default:return "介质待核实";
    }
}
// 只接受成功且可解释的账户查询。空结果和匹配记录均不证明许可。
// 无票据分支还需系统逐项确认 RightsId 为零，见 install_system.cpp。
bool accountQueryKnown(const InstallReport& report) {
    if (!report.accountKnown || report.rightsError) return false;
    switch (report.rights) {
        case InstallRights::NoRecord:
        case InstallRights::MatchedRecord:
        case InstallRights::Confirmed:
            return true;
        default:
            return false;
    }
}
// 0x410 仅提供线索。必须有独立完整的应用枚举与两处内容库空结果。
// 不改写原始查询状态，也不采信失败调用写入的输出参数。
bool emptyInventory(const InstallReport& r) {
    const auto absent=InstallReport::nsTitleNotFound;
    return r.nsReady && !r.nsError && r.ncmReady && !r.ncmError &&
           r.recordsRead && !r.recordFound && r.sdIndexRead && !r.sdIndexed &&
           r.internalIndexRead && !r.internalIndexed && !r.metaConflict &&
           !r.entityPresent && !r.actualVersion && !r.specificKeyPresent && !r.sdFilesPresent &&
           (r.entityResult==absent || (!r.entityResult && r.entityRead)) &&
           (r.countResult==absent || (!r.countResult && r.metaRead)) &&
           (r.localRightsResult==absent || !r.localRightsResult);
}
bool stagingEnvironment(const InstallReport& r) {
    return r.validId() && r.accountKnown && !r.rightsError &&
           r.applicationMode && r.running==RunningState::Clear && !r.processError &&
           r.systemVersion && *r.systemVersion && r.expectedVersion &&
           r.verification==InstallVerification::Pending && !r.verificationError &&
           r.storageOpen && r.sdDatabaseOpen && r.sdFreeBytes && r.sdTotalBytes &&
           *r.sdFreeBytes>0 && *r.sdFreeBytes<=*r.sdTotalBytes && *r.sdFreeBytes>=r.requiredBytes;
}
}
bool InstallReport::validId() const {
    // Atmosphère ncm_content_meta_id.hpp 中的应用标识范围。只接受单一本体。
    return applicationId>=0x0100000000010000ULL && applicationId<=0x01ffffffffffffffULL &&
           (applicationId&0xfff)==0;
}
void InstallReport::classify() {
    state=InstallPresence::Unknown;
    if (!validId()) return;
    if (metaConflict) {state=InstallPresence::Conflict;return;}
    if (titleNotFoundHint()) {
        if (recordFound || entityPresent || actualVersion || sdIndexed || internalIndexed ||
            specificKeyPresent || sdFilesPresent || rights==InstallRights::OtherUser ||
            rights==InstallRights::NoRights) {
            state=InstallPresence::Conflict;
            return;
        }
        if (!emptyInventory(*this) || !stagingEnvironment(*this)) return;
        if (localRightsResult==nsTitleNotFound && rights==InstallRights::Unknown)
            rights=InstallRights::NoRecord;
        if (rights==InstallRights::NoRecord) state=InstallPresence::Absent;
        return;
    }
    if (actualVersion) {
        if (!metaRead || !entityRead || !recordsRead) return;
        if (!entityPresent || !recordFound || (media==InstallMedia::SdCard && sdIndexRead && !sdIndexed) ||
            (media==InstallMedia::BuiltIn && internalIndexRead && !internalIndexed)) {
            state=InstallPresence::Conflict;
            return;
        }
        if (!expectedVersion) state=InstallPresence::Present;
        else state=actualVersion==expectedVersion?InstallPresence::Expected:InstallPresence::Different;
        return;
    }
    if (entityPresent || recordFound || sdIndexed || internalIndexed) {
        state=InstallPresence::Conflict;
        return;
    }
    if (metaRead && entityRead && recordsRead && sdIndexRead && internalIndexRead)
        state=InstallPresence::Absent;
}
bool InstallReport::present() const {
    return state==InstallPresence::Expected || state==InstallPresence::Different || state==InstallPresence::Present;
}
bool InstallReport::canStage() const {
    // 仅说明可继续检查 SD 上的暂存文件。这里的能力绝不能直接用于授权系统写入。
    return state==InstallPresence::Absent && stagingEnvironment(*this) && emptyInventory(*this) &&
           accountQueryKnown(*this) && (!titleNotFoundHint() || rights==InstallRights::NoRecord);
}
bool InstallReport::allowedToInstall() const {
    // NS 的本地权利记录没有足够语义证明授权。当前查询不会生成 Confirmed。
    return !titleNotFoundHint() && canStage() && rights==InstallRights::Confirmed && !rightsError && expectedVersion &&
           requiredBytes && systemVersion && minimumSystemVersion && *systemVersion>=*minimumSystemVersion;
}
bool InstallReport::canVerify() const {
    return !entityResult && !countResult && !localRightsResult &&
           validId() && accountQueryKnown(*this) && applicationMode && running==RunningState::Clear &&
           !processError && nsReady && !nsError && ncmReady && !ncmError &&
           !verificationError && (verification==InstallVerification::Pending ||
                                   verification==InstallVerification::Checked) &&
           state==InstallPresence::Expected && actualVersion && !metaConflict &&
           actualVersion==expectedVersion && media==InstallMedia::SdCard &&
           sdIndexed && specificKeyPresent && storageOpen && sdDatabaseOpen &&
           entityPresent && recordFound && metaRead && recordsRead && entityRead &&
           internalIndexRead && !internalIndexed && sdIndexRead && sdFilesPresent && launchVersionAccepted &&
           systemVersion && *systemVersion && minimumSystemVersion && *systemVersion>=*minimumSystemVersion;
}
bool InstallReport::verified() const {
    return canVerify() && verification==InstallVerification::Checked;
}
string InstallReport::titleLine() const {
    if (!validId()) return "无效的游戏本体 ID";
    if (titleNotFoundHint()) {
        if (canStage()) return "本机未安装 (NS 0x410)";
        if (state==InstallPresence::Conflict) return "主机记录冲突 (NS 0x410)，请保留现场";
        return "安装状态待核实 (NS 0x410)"+resultCode(nsError?nsError:ncmError);
    }
    if (state==InstallPresence::Absent) return "本机未安装，未发现本体记录";
    if (state==InstallPresence::Conflict) return "存在关联记录或状态冲突，请保留现场";
    if (!present()) return "安装状态待核实"+resultCode(nsError?nsError:ncmError);
    string version="本体 "+to_string(*actualVersion)+" · "+medium(media);
    if (state==InstallPresence::Different)
        return version+(*actualVersion>*expectedVersion?" · 禁止降级":" · 版本不同");
    return version+(state==InstallPresence::Expected?" · 版本相同":" · 目标版本未知");
}
string InstallReport::rightsLine() const {
    if (!accountKnown) return "无法核实本机账户"+resultCode(rightsError);
    if (rightsError) return "账户权利查询失败，已停止处理"+resultCode(rightsError);
    if (titleNotFoundHint() && canStage()) return "无本体记录，授权待核实";
    switch (rights) {
        case InstallRights::NoRights:return "系统明确报告无权使用";
        case InstallRights::MatchedRecord:return "有本账号记录，授权待核实";
        case InstallRights::NoRecord:return "未查到本机权利记录，授权待核实";
        case InstallRights::OtherUser:return "记录不属于本账号，授权待核实";
        case InstallRights::Confirmed:return "使用权已核实";
        default:return "使用权未知"+resultCode(rightsError);
    }
}
string InstallReport::storageLine() const {
    if (!ncmReady || !storageOpen || !sdDatabaseOpen || !sdFreeBytes || !sdTotalBytes ||
        !*sdTotalBytes || *sdFreeBytes>*sdTotalBytes)
        return "无法核实 SD 内容存储服务"+resultCode(ncmError);
    char buf[54]{};
    std::snprintf(buf,sizeof buf,"SD 可用 %.2f GiB",double(*sdFreeBytes)/(1024*1024*1024));
    return string(buf)+(ncmError?" · NCM 查询失败"+resultCode(ncmError):
        !*sdFreeBytes || *sdFreeBytes<requiredBytes?" · 空间不足":" · NCM 可读");
}
string InstallReport::systemLine() const {
    string label=hosVersion?"HOS "+to_string((hosVersion>>16)&255)+"."+
        to_string((hosVersion>>8)&255)+"."+to_string(hosVersion&255):"HOS 未知";
    if (!applicationMode) return label+" · 请用完整应用模式";
    if (running==RunningState::Conflict) return label+" · 进程冲突";
    if (running!=RunningState::Clear) return label+" · 进程待核实"+resultCode(processError);
    if (!systemVersion || !minimumSystemVersion) return label+" · 最低系统待核实";
    return label+(*systemVersion<*minimumSystemVersion?" · 低于本体要求":" · 满足已装本体版本要求");
}
string InstallReport::verificationLine() const {
    if (verified()) return "SD 本体和内容版本校验通过，仍需核实使用权并启动验证";
    if (!accountQueryKnown(*this)) return rightsLine()+"，请保留现场";
    switch (verification) {
        case InstallVerification::Failed:return "系统校验失败"+resultCode(verificationError);
        case InstallVerification::Unavailable:return "无法启动系统校验"+resultCode(verificationError);
        case InstallVerification::Checked:return "系统校验结束，复查条件不足，待核实";
        default:return "校验结果待核实";
    }
}
string InstallReport::reason() const {
    if (!validId()) return titleLine();
    if (!accountQueryKnown(*this)) return rightsLine();
    if (!applicationMode || running!=RunningState::Clear) return systemLine();
    if (state==InstallPresence::Expected && media==InstallMedia::SdCard && !canVerify()) {
        if (!systemVersion || !minimumSystemVersion || *systemVersion<*minimumSystemVersion) return systemLine();
        return "主机记录或本体内容不完整，待核实"+resultCode(nsError?nsError:ncmError);
    }
    if (state!=InstallPresence::Absent) return titleLine();
    if (!systemVersion || !*systemVersion) return "无法确认当前系统内容版本";
    if (!expectedVersion) return "目标内容版本未知";
    if (!requiredBytes) return "安装所需空间未确认";
    if (!canStage()) return storageLine();
    if (rights!=InstallRights::Confirmed || rightsError) return rightsLine();
    if (!allowedToInstall()) return systemLine();
    return "系统前置条件已核实";
}

#ifdef __SWITCH__
namespace {
bool success(Result result,U32& error) {
    if (R_SUCCEEDED(result)) return true;
    if (!error) error=result;
    return false;
}
bool sameUid(AccountUid a,AccountUid b) {
    return a.uid[0]==b.uid[0] && a.uid[1]==b.uid[1];
}
void processState(InstallReport& out) {
    out.applicationMode=appletGetAppletType()==AppletType_Application;
    if (!out.applicationMode || !success(pmdmntInitialize(),out.processError)) return;
    u64 foreground=0,self=0,host=0;
    auto rc=pmdmntGetApplicationProcessId(&foreground);
    pmdmntExit();
    if (!success(rc,out.processError) ||
        !success(svcGetProcessId(&self,CUR_PROCESS_HANDLE),out.processError) ||
        !success(svcGetInfo(&host,InfoType_ProgramId,CUR_PROCESS_HANDLE,0),out.processError) ||
        !host || !self || !foreground) return;
    out.running=foreground==self && (host&~0xfffull)!=out.applicationId ?
        RunningState::Clear:RunningState::Conflict;
}
void accountState(InstallReport& out,AccountUid uid) {
    if (!accountUidIsValid(&uid) ||
        !success(accountInitialize(AccountServiceType_Application),out.rightsError)) return;
    AccountProfile profile{};
    if (success(accountGetProfile(&profile,uid),out.rightsError)) {
        AccountProfileBase base{};
        if (success(accountProfileGet(&profile,nullptr,&base),out.rightsError))
            out.accountKnown=sameUid(uid,base.uid);
        accountProfileClose(&profile);
    }
    accountExit();
}
void localRights(InstallReport& out,AccountUid uid) {
    if (!out.accountKnown) return;
    NsApplicationRightsOnClient table[3]{};
    s32 count=-1;
    out.localRightsResult=nsGetApplicationRightsOnClient(table,3,out.applicationId,uid,3,&count);
    if (out.localRightsResult==InstallReport::nsTitleNotFound) return;
    if (!success(out.localRightsResult,out.rightsError) ||
        count<0 || count>3) return;
    // flags_x18 与 flags_x19 未文档化，记录出现仅能证明检索到条目。
    if (!count) {out.rights=InstallRights::NoRecord;return;}
    bool matched=false;
    for (int i=0;i<count;i++) {
        const auto& record=table[i];
        if (record.application_id!=out.applicationId || !accountUidIsValid(&record.uid)) return;
        matched|=sameUid(record.uid,uid);
    }
    out.rights=matched?InstallRights::MatchedRecord:InstallRights::OtherUser;
}
void checkRecords(InstallReport& out) {
    NsApplicationRecord records[32]{};
    for (s32 offset=0;offset<16384;) {
        s32 n=-1;
        if (!success(nsListApplicationRecord(records,32,offset,&n),out.nsError) || n<0 || n>32) return;
        for (int i=0;i<n;i++) {
            if (records[i].application_id==out.applicationId) {
                out.recordFound=true;
                out.recordsRead=true;
                return;
            }
        }
        if (!n) {out.recordsRead=true;return;}
        offset+=n;
    }
}
void checkMeta(InstallReport& out) {
    bool present=false;
    out.entityResult=nsIsAnyApplicationEntityInstalled(out.applicationId,&present);
    if (out.entityResult!=InstallReport::nsTitleNotFound) {
        out.entityRead=success(out.entityResult,out.nsError);
        if (out.entityRead) out.entityPresent=present;
    }
    NsApplicationContentMetaStatus entries[16]{};
    s32 total=-1;
    out.countResult=nsCountApplicationContentMeta(out.applicationId,&total);
    if (out.countResult==InstallReport::nsTitleNotFound) return;
    if (!success(out.countResult,out.nsError) || total<0 || total>16384) return;
    if (total && !out.entityPresent) out.metaConflict=true;
    for (s32 offset=0;offset<total;) {
        s32 n=0;
        if (!success(nsListApplicationContentMetaStatus(out.applicationId,offset,entries,16,&n),out.nsError) ||
            n<=0 || n>16 || n>total-offset) return;
        for (int i=0;i<n;i++) {
            const auto& item=entries[i];
            if (item.meta_type!=NcmContentMetaType_Application) continue;
            if (item.application_id!=out.applicationId || out.actualVersion) {out.metaConflict=true;continue;}
            out.actualVersion=item.version;
            switch (item.storageID) {
                case NcmStorageId_BuiltInUser:out.media=InstallMedia::BuiltIn;break;
                case NcmStorageId_SdCard:out.media=InstallMedia::SdCard;break;
                case NcmStorageId_GameCard:out.media=InstallMedia::GameCard;break;
                default:out.media=InstallMedia::Other;break;
            }
            // ContentMetaRightsCheck::NoRights。NotChecked (0) 不能作肯定推断。
            if (item.rights_check==4) out.rights=InstallRights::NoRights;
            else if (unsigned(item.rights_check)>4) out.rights=InstallRights::Unknown;
        }
        offset+=n;
    }
    out.metaRead=true;
    if (out.actualVersion)
        out.launchVersionAccepted=success(nsCheckApplicationLaunchVersion(out.applicationId),out.nsError);
}
void systemState(InstallReport& out) {
    NsSystemDeliveryInfo system{};
    if (R_SUCCEEDED(nsGetSystemDeliveryInfo(&system)) && system.data.system_update_version)
        out.systemVersion=system.data.system_update_version;
}

// 仅读取元数据、内容 ID 与文件大小。保留每个服务的错误，失败不构造“未安装”。
void inspectSdFiles(InstallReport& out,NcmContentMetaDatabase& db,NcmContentStorage& storage) {
    NcmContentMetaKey key{};
    key.id=out.applicationId;
    key.version=*out.actualVersion;
    key.type=NcmContentMetaType_Application;
    key.install_type=NcmContentInstallType_Full;
    if (!success(ncmContentMetaDatabaseHas(&db,&out.specificKeyPresent,&key),out.ncmError) ||
        !out.specificKeyPresent) return;
    u32 required=0;
    if (success(ncmContentMetaDatabaseGetRequiredSystemVersion(&db,&required,&key),out.ncmError))
        out.minimumSystemVersion=required;
    bool main=false,control=false;
    for (s32 offset=0;offset<4096;) {
        NcmContentInfo info[16]{};
        s32 n=0;
        if (!success(ncmContentMetaDatabaseListContentInfo(&db,&n,info,16,&key,offset),out.ncmError) ||
            n>16 || n<0) return;
        if (!n) {out.sdFilesPresent=main && control;return;}
        for (int i=0;i<n;i++) {
            const auto& file=info[i];
            bool present=false;
            s64 actual=0;
            auto size=(U64(file.size_high)<<32)|file.size_low;
            if (!size || !success(ncmContentStorageHas(&storage,&present,&file.content_id),out.ncmError) ||
                !present || !success(ncmContentStorageGetSizeFromContentId(&storage,&actual,&file.content_id),out.ncmError) ||
                actual<=0 || U64(actual)!=size) return;
            if (file.content_type==NcmContentType_Program && file.id_offset==0) main=true;
            if (file.content_type==NcmContentType_Control) control=true;
        }
        offset+=n;
    }
}
void inventory(InstallReport& out,NcmStorageId medium,NcmContentStorage& storage) {
    NcmContentMetaDatabase db{};
    if (!success(ncmOpenContentMetaDatabase(&db,medium),out.ncmError)) return;
    const bool sd=medium==NcmStorageId_SdCard;
    if (sd) out.sdDatabaseOpen=true;
    NcmContentMetaKey keys[2]{};
    s32 total=-1,n=-1;
    // List 通过最小与最大 ID 限定到唯一应用。独立于 NS 检查残留记录。
    if (success(ncmContentMetaDatabaseList(&db,&total,&n,keys,2,NcmContentMetaType_Application,
             0,out.applicationId,out.applicationId,NcmContentInstallType_Unknown),out.ncmError) &&
        total>=0 && n>=0 && n<=2 && n<=total && (!total || n)) {
        bool matching=true;
        for (int i=0;i<n;i++) if (keys[i].id!=out.applicationId ||
            keys[i].type!=NcmContentMetaType_Application || keys[i].install_type!=NcmContentInstallType_Full)
            matching=false;
        if (!matching || total>1) out.metaConflict=true;
        if (sd) {
            out.sdIndexRead=matching;
            out.sdIndexed=total>0;
            if (matching && total==1 && out.actualVersion && out.media==InstallMedia::SdCard &&
                out.storageOpen) inspectSdFiles(out,db,storage);
        } else {
            out.internalIndexRead=matching;
            out.internalIndexed=total>0;
        }
    }
    ncmContentMetaDatabaseClose(&db);
}
void contentState(InstallReport& out) {
    if (!success(ncmInitialize(),out.ncmError)) return;
    out.ncmReady=true;
    NcmContentStorage storage{};
    out.storageOpen=success(ncmOpenContentStorage(&storage,NcmStorageId_SdCard),out.ncmError);
    if (out.storageOpen) {
        s64 free=0,total=0;
        if (success(ncmContentStorageGetFreeSpaceSize(&storage,&free),out.ncmError) && free>=0)
            out.sdFreeBytes=U64(free);
        if (success(ncmContentStorageGetTotalSpaceSize(&storage,&total),out.ncmError) && total>0)
            out.sdTotalBytes=U64(total);
    }
    inventory(out,NcmStorageId_SdCard,storage);
    inventory(out,NcmStorageId_BuiltInUser,storage);
    if (out.storageOpen) ncmContentStorageClose(&storage);
    ncmExit();
}
struct VerifyRequest {
    static constexpr size_t size=0x100000;
    NsProgressAsyncResult operation{};
    void* memory=memalign(0x1000,size);
    bool active=false;
    ~VerifyRequest() {
        // libnx 先取消/等待完成再关闭对象。服务持有转移内存期间不得释放该缓冲区。
        if (active) nsProgressAsyncResultClose(&operation);
        std::free(memory);
        nsExit();
    }
};
}
InstallReport inspectInstall(U64 applicationId,AccountUid uid,std::optional<U32> expectedVersion,U64 requiredBytes) {
    InstallReport out;
    out.applicationId=applicationId;
    out.expectedVersion=expectedVersion;
    out.requiredBytes=requiredBytes;
    out.hosVersion=hosversionGet();
    if (!out.validId()) return out;
    accountState(out,uid);
    processState(out);
    if (success(nsInitialize(),out.nsError)) {
        out.nsReady=true;
        systemState(out);
        localRights(out,uid);
        checkRecords(out);
        checkMeta(out);
        nsExit();
    }
    contentState(out);
    out.classify();
    return out;
}
InstallReport verifyInstalled(U64 applicationId,AccountUid uid,U32 expectedVersion,
                              std::function<void(U64,U64)> progress) {
    auto out=inspectInstall(applicationId,uid,expectedVersion);
    if (!out.canVerify()) return out;
    if (!success(nsInitialize(),out.verificationError)) {
        out.verification=InstallVerification::Unavailable;
        return out;
    }
    Result rc=0;
    {
        VerifyRequest task;
        if (!task.memory) {
            out.verification=InstallVerification::Unavailable;
            out.verificationError=MAKERESULT(Module_Libnx,LibnxError_OutOfMemory);
            return out;
        }
        rc=nsRequestVerifyApplication(&task.operation,applicationId,7,task.memory,task.size);
        if (R_FAILED(rc)) {
            out.verification=InstallVerification::Unavailable;
            out.verificationError=rc;
            return out;
        }
        task.active=true;
        for (;;) {
            rc=nsProgressAsyncResultWait(&task.operation,250000000);
            if (R_VALUE(rc)!=KERNELRESULT(TimedOut)) break;
            NsSystemUpdateProgress actual{};
            if (progress && R_SUCCEEDED(nsProgressAsyncResultGetProgress(&task.operation,&actual,sizeof actual)) &&
                actual.current_size>=0 && actual.total_size>0)
                progress(U64(std::min(actual.current_size,actual.total_size)),U64(actual.total_size));
        }
        if (R_SUCCEEDED(rc)) rc=nsProgressAsyncResultGet(&task.operation);
        if (R_SUCCEEDED(rc)) rc=nsProgressAsyncResultGetDetailResult(&task.operation);
    }
    // 重新建立 NS 与 NCM 查询，避免把校验前已缓存的状态当作校验后的结果。
    auto after=inspectInstall(applicationId,uid,expectedVersion);
    after.verificationError=rc;
    if (R_FAILED(rc)) after.verification=InstallVerification::Failed;
    else if (after.canVerify() && after.rights==out.rights)
        after.verification=InstallVerification::Checked;
    // 即使异步请求返回成功，复查信息缺失或权利记录变化也须保持 Pending。
    return after;
}
#endif
}
