#include "install_check.hpp"
#include <iostream>
#include <stdexcept>

using namespace sv;
int total=0;
void check(bool pass,const char* test) {
    if (!pass || scenario.streams || scenario.nsSessions) throw std::runtime_error(test);
    std::cout<<"OK "<<++total<<" "<<test<<"\n";
}
InstallReport scan() {
    return inspectInstall(scenario.id,scenario.user,0,400);
}
InstallReport verify() {
    return verifyInstalled(scenario.id,scenario.user,0);
}
void titleNotFoundDiagnostics() {
    constexpr Result missing=0x410;
    for (int mask=1;mask<8;++mask) {
        scenario={};
        scenario.entityRc=(mask&1)?missing:0;
        scenario.countRc=(mask&2)?missing:0;
        scenario.rightsRc=(mask&4)?missing:0;
        scenario.record=(mask&4)?1:0; // 错误响应同时写出假记录，读取端须忽略。
        auto result=scan();
        check(result.titleNotFoundHint() && result.entityResult==scenario.entityRc &&
              result.countResult==scenario.countRc && result.localRightsResult==scenario.rightsRc &&
              result.state==InstallPresence::Absent && !result.present() && result.canStage() &&
              result.rights==InstallRights::NoRecord && !result.allowedToInstall() &&
              !result.canVerify() && !result.verified() && !result.launchVersionAccepted &&
              result.titleLine().find("本机未安装")!=std::string::npos &&
              result.titleLine().find("0x410")!=std::string::npos &&
              result.rightsLine()=="无本体记录，授权待核实",
              "per-query NS 0x410 requires independent empty inventory and grants no rights");
    }
    auto reject=[](void (*change)(),const char* name) {
        scenario={};
        scenario.entityRc=scenario.countRc=scenario.rightsRc=0x410;
        change();
        const auto r=scan();
        check(r.state!=InstallPresence::Absent && !r.present() && !r.canStage() && !r.canVerify() &&
              !r.allowedToInstall() && !r.verified() && !verify().verified() && !scenario.requests &&
              r.titleLine().find("本机未安装")==std::string::npos &&
              r.rightsLine()!="无本体记录，授权待核实",name);
    };
    reject([]{scenario.stale=true;},"0x410 with residual NS application record");
    reject([]{scenario.installed=true;},"0x410 with existing application");
    reject([]{scenario.entityRc=0;scenario.entityOnly=true;},"0x410 conflicts with existing NS entity");
    reject([]{scenario.sdOnly=true;},"0x410 with SD-only content metadata");
    reject([]{scenario.internalOnly=true;},"0x410 with built-in-only content metadata");
    reject([]{scenario.recordsRc=0x410;},"0x410 on NS enumeration is an error");
    reject([]{scenario.missingRecordsCount=true;},"incomplete NS enumeration cannot prove absence");
    reject([]{scenario.sdIndexRc=0x410;},"0x410 on SD index is an error");
    reject([]{scenario.internalIndexRc=0x410;},"0x410 on internal index is an error");
    reject([]{scenario.accountRc=0x410;},"0x410 on account lookup is an error");
    reject([]{scenario.nsRc=0x410;},"0x410 initializing NS is an error");
    reject([]{scenario.countRc=0x411;},"other metadata count errors cannot be ignored");
    reject([]{scenario.countRc=0;scenario.invalidCount=true;},"malformed count cannot prove absence");
    reject([]{scenario.entityRc=0x80000410;},"non-exact entity result cannot be masked to 0x410");
    reject([]{scenario.rightsRc=0x411;},"other rights errors cannot be ignored");
    reject([]{scenario.rightsRc=0;scenario.record=2;},"different user cannot use the missing-title path");
    reject([]{scenario.rightsRc=0;},"existing rights record cannot be replaced by inferred NoRecord");
    reject([]{scenario.unknownSystem=true;},"unknown firmware prevents missing-title inference");
    reject([]{scenario.processConflict=true;},"conflicting foreground prevents missing-title inference");
    reject([]{scenario.noSpace=true;},"insufficient SD space prevents missing-title staging");
    scenario={};scenario.installed=true;scenario.metadataRc=0x410;
    auto failed=scan();
    check(!failed.titleNotFoundHint() && failed.nsError==missing && !failed.canStage() && !failed.canVerify(),
          "0x410 reading content rows is not a valid title lookup");
    scenario={};
}
void changesDuringVerification() {
    // 在异步系统校验已经开始、最终重新查询尚未执行时改变服务响应。
    auto rejectChange=[](void (*change)(),const char* name) {
        scenario={};
        scenario.installed=true;
        auto report=verifyInstalled(scenario.id,scenario.user,0,[change](u64,u64){ change(); });
        check(scenario.requests==1 && scenario.closed==1 && !report.verified() &&
              report.verification!=InstallVerification::Checked && !report.allowedToInstall(),name);
    };
    rejectChange([]{scenario.denied=true;},"rights query failed after async request");
    rejectChange([]{scenario.record=2;},"rights owner changed after async request");
    rejectChange([]{scenario.record=0;},"matching record became empty after async request");
    rejectChange([]{scenario.rights=4;},"explicit denial during verification");
    rejectChange([]{scenario.rights=255;},"unexpected rights status during verification");
    rejectChange([]{scenario.rightsRc=0x410;},"title not found after verification retains pending state");
    rejectChange([]{scenario.processConflict=true;},"foreground changed during verification");
    rejectChange([]{scenario.unknownSystem=true;},"system requirements became unreadable");
    rejectChange([]{scenario.corrupt=true;},"content size changed during verification");
}
int main() try {
    titleNotFoundDiagnostics();
    auto state=scan();
    check(state.state==InstallPresence::Absent && state.canStage() && !state.allowedToInstall(),
          "no title found, records alone never prove authorization");
    check(state.rights==InstallRights::MatchedRecord,"matching uid + title record");
    scenario.record=0;
    auto empty=scan();
    check(empty.rights==InstallRights::NoRecord && empty.canStage() && !empty.allowedToInstall() &&
          empty.rightsLine().find("授权待核实")!=std::string::npos,
          "empty result allows only conditional staging and never proves ownership");
    scenario.record=2;
    check(scan().rights==InstallRights::OtherUser && !scan().canStage() && !scan().allowedToInstall(),
          "another user is not authority");
    scenario.denied=true;
    check(scan().rights==InstallRights::Unknown && !scan().canStage() && !scan().allowedToInstall(),
          "rights service failure fails closed");
    auto uncertain=state;
    uncertain.rights=InstallRights::Unknown;
    check(!uncertain.canStage() && !uncertain.allowedToInstall(),"unknown without error still blocks staging");
    uncertain=empty;
    uncertain.rightsError=0x123;
    check(!uncertain.canStage() && !uncertain.allowedToInstall(),"stale empty result cannot mask query error");
    uncertain=state;
    uncertain.verification=InstallVerification::Failed;
    check(!uncertain.canStage(),"failed verification cannot be reused for staging");
    scenario={};scenario.unknownSystem=true;
    check(!scan().canStage(),"unknown firmware blocks staging");
    scenario={};
    check(!inspectInstall(scenario.id,{},0).canStage(),"no selected user");
    check(!inspectInstall(0x010000000000F000,scenario.user,0).canStage(),"reject synthetic/system titles");
    check(!inspectInstall(scenario.id|0x800,scenario.user,0).canStage(),"reject patch id");
    scenario.processConflict=true;
    check(!scan().canStage(),"another foreground application");
    scenario={};scenario.host=scenario.id;
    check(!scan().canStage(),"same game used as homebrew host");
    scenario={};scenario.mode=2;
    check(!scan().canStage(),"applet mode");
    scenario={};scenario.inaccessible=true;
    check(scan().state==InstallPresence::Unknown && !scan().canStage(),"content service inaccessible");
    scenario={};scenario.hidden=true;
    check(!scan().canStage(),"unreadable application record");
    scenario={};scenario.noSpace=true;
    check(!scan().canStage(),"SD full");
    scenario={};
    check(!inspectInstall(scenario.id,scenario.user,0,501).canStage(),"insufficient remaining peak capacity");
    scenario.stale=true;
    check(scan().state==InstallPresence::Conflict && !scan().canStage(),"orphan NS application record");
    scenario={};scenario.partial=true;
    check(scan().state==InstallPresence::Conflict && !scan().canStage(),"incomplete NCM record");
    scenario={};scenario.installed=true;scenario.rights=4;
    check(scan().rights==InstallRights::NoRights && !scan().canVerify() && !verify().verified() &&
          !scenario.requests,"explicit NoRights takes priority");
    scenario={};scenario.installed=true;scenario.rights=255;
    check(scan().rights==InstallRights::Unknown && !verify().verified() && !scenario.requests,
          "unrecognized metadata rights value blocks verification");
    scenario={};scenario.installed=true;scenario.denied=true;
    check(!scan().canVerify() && !verify().verified() && !scenario.requests,"no verify with rights service failure");
    scenario={};scenario.installed=true;scenario.record=2;
    check(!scan().canVerify() && !verify().verified() && !scenario.requests,"no verify for different user");
    scenario={};scenario.installed=true;scenario.record=0;
    auto noRecord=verify();
    check(noRecord.verified() && !noRecord.allowedToInstall() && noRecord.rights==InstallRights::NoRecord &&
          noRecord.verificationLine().find("仍需核实使用权")!=std::string::npos,
          "checking installed content with no record grants no license");
    scenario={};scenario.installed=true;scenario.version=12;
    check(scan().state==InstallPresence::Different && !verify().verified() && !scenario.requests,"different version");
    check(inspectInstall(scenario.id,scenario.user,std::nullopt).state==InstallPresence::Present,
          "unknown content version distinct from zero");
    scenario.version=0;scenario.sd=false;
    check(!verify().verified() && !scenario.requests,"internal storage does not count");
    scenario.sd=true;scenario.wrongTitle=true;
    check(!verify().verified() && !scenario.requests,"wrong title id");
    scenario.wrongTitle=false;
    check(scan().canVerify() && !scan().verified(),"metadata without asynchronous check");
    bool tick=false;
    auto checked=verifyInstalled(scenario.id,scenario.user,0,[&](u64 done,u64 size){tick=done==33 && size==100;});
    check(checked.verified() && tick && scenario.closed==1 && scenario.lastPoll==2,"progress, completion and full requery");
    check(!checked.allowedToInstall(),"verification is not an install authorization");
    auto stale=checked;
    stale.rights=InstallRights::Unknown;
    check(!stale.canVerify() && !stale.verified(),"checked flag cannot mask unknown rights");
    stale=checked;
    stale.rightsError=0x123;
    check(!stale.canVerify() && !stale.verified(),"checked flag cannot mask an account query error");
    stale=checked;
    stale.processError=1;
    check(!stale.verified(),"checked flag cannot mask a conflicting foreground result");
    scenario.error=88;
    check(verify().verification==InstallVerification::Failed && !verify().verified(),"system check failed");
    scenario.error=0;scenario.detailError=true;
    check(!verify().verified(),"detail check failed");
    scenario.detailError=false;scenario.unknownSystem=true;
    check(!verify().verified(),"unknown system compatibility");
    scenario.unknownSystem=false;scenario.wrongSystem=true;
    check(!verify().verified(),"system version too low");
    scenario.wrongSystem=false;scenario.corrupt=true;
    check(!verify().verified(),"mismatched SD file size");
    scenario.corrupt=false;scenario.misplaced=true;
    check(!verify().verified(),"storage changed during verification");
    check(scenario.requests==scenario.closed,"all async operations closed");
    changesDuringVerification();
    std::cout<<"PASS "<<total<<" installation checks with synthetic service responses\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr<<"FAIL "<<e.what()<<"\n";
    return 1;
}
