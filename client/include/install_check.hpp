#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#ifdef __SWITCH__
#include <switch.h>
#endif

namespace sv {

enum class InstallPresence { Unknown, Absent, Expected, Different, Present, Conflict };
enum class InstallRights { Unknown, NoRecord, OtherUser, MatchedRecord, NoRights, Confirmed };
enum class InstallVerification { Pending, Unavailable, Failed, Checked };
enum class InstallMedia { Unknown, SdCard, BuiltIn, GameCard, Other };
enum class RunningState { Unknown, Clear, Conflict };

struct InstallReport {
    using U32 = std::uint32_t;
    using U64 = std::uint64_t;

    U64 applicationId=0,requiredBytes=0;
    std::optional<U32> expectedVersion,actualVersion,systemVersion,minimumSystemVersion;
    std::optional<U64> sdFreeBytes,sdTotalBytes;
    U32 hosVersion=0,nsError=0,rightsError=0,ncmError=0,processError=0,verificationError=0;
    // 只在这三项按 Title ID 读取的 NS 调用中区分“查无本体”。原始返回码始终保留。
    static constexpr U32 nsTitleNotFound=0x410;
    U32 entityResult=0,countResult=0,localRightsResult=0;
    bool titleNotFoundHint() const {
        return entityResult==nsTitleNotFound || countResult==nsTitleNotFound ||
               localRightsResult==nsTitleNotFound;
    }
    InstallPresence state=InstallPresence::Unknown;
    InstallRights rights=InstallRights::Unknown;
    InstallMedia media=InstallMedia::Unknown;
    RunningState running=RunningState::Unknown;
    InstallVerification verification=InstallVerification::Pending;
    bool accountKnown=false,applicationMode=false;
    bool nsReady=false,ncmReady=false,storageOpen=false,sdDatabaseOpen=false;
    bool recordsRead=false,recordFound=false,metaRead=false,metaConflict=false;
    bool entityRead=false,entityPresent=false,sdIndexRead=false,sdIndexed=false;
    bool internalIndexRead=false,internalIndexed=false;
    bool specificKeyPresent=false,sdFilesPresent=false,launchVersionAccepted=false;
    bool validId() const;
    bool present() const;
    bool canVerify() const;
    bool canStage() const;
    bool allowedToInstall() const;
    bool verified() const;
    std::string titleLine() const;
    std::string rightsLine() const;
    std::string storageLine() const;
    std::string systemLine() const;
    std::string verificationLine() const;
    std::string reason() const;
    void classify();
};

#ifdef __SWITCH__
// expectedVersion 是 Application 本体的内容版本号。0 为有效版本，未知使用 std::nullopt。
// requiredBytes 为剩余峰值预算，传 0 时只做诊断，绝不放行安装。
InstallReport inspectInstall(std::uint64_t applicationId,AccountUid uid,
                             std::optional<std::uint32_t> expectedVersion,std::uint64_t requiredBytes=0);
// 仅为当前已经存在的 SD 本体启动系统校验。在工作线程调用，函数会等待异步任务结束。
// 回调的参数是已检查和总字节数，只在系统提供有效进度时触发。
InstallReport verifyInstalled(std::uint64_t applicationId,AccountUid uid,std::uint32_t expectedVersion,
                              std::function<void(std::uint64_t,std::uint64_t)> progress={});
#endif

}
