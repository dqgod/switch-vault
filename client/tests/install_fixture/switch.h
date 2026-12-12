#pragma once
// 仅供 Windows 测试进程传入的 libnx 替身，不在 NRO 的头文件搜索路径内。
#ifndef SV_INSTALL_TEST
#error This directory must only be used by the isolated installation test
#endif
#include <cstdint>
#include <cstdlib>
#include <cassert>
using u8=uint8_t;
using u32=uint32_t;
using u64=uint64_t;
using s32=int32_t;
using s64=int64_t;
using Result=u32;
constexpr int CUR_PROCESS_HANDLE=1,InfoType_ProgramId=18;
constexpr int AppletType_Application=0,AccountServiceType_Application=0;
constexpr int NcmContentMetaType_Application=128,NcmContentInstallType_Full=0,NcmContentInstallType_Unknown=7;
constexpr int NcmContentType_Program=1,NcmContentType_Control=3;
enum NcmStorageId {NcmStorageId_GameCard=2,NcmStorageId_BuiltInUser=4,NcmStorageId_SdCard=5};
#define KERNELRESULT(x) 12
#define R_VALUE(x) (x)
#define R_SUCCEEDED(x) ((x)==0)
#define R_FAILED(x) ((x)!=0)
#define MAKERESULT(a,b) 35

struct AccountUid {u64 uid[2];};
struct AccountProfile { AccountUid uid; };
struct AccountProfileBase { AccountUid uid; };
struct NsApplicationRightsOnClient { u64 application_id; AccountUid uid; };
struct NsApplicationRecord { u64 application_id; };
struct NsApplicationContentMetaStatus { u64 application_id;u32 version;int meta_type,storageID,rights_check; };
struct NsSystemDeliveryInfo { struct {u32 system_update_version;} data; };
struct NcmContentMetaKey { u64 id;u32 version;int type,install_type; };
struct NcmContentMetaDatabase { NcmStorageId medium; };
struct NcmContentStorage {};
struct NcmContentInfo { int content_id,content_type,id_offset;u32 size_low;u8 size_high; };
struct NsProgressAsyncResult {int waits;};
struct NsSystemUpdateProgress { s64 current_size,total_size; };
struct Sim {
    u64 id=0x0100123456789000ULL,host=0x0100999999999000ULL;
    AccountUid user{{91,23}};
    u32 version=0;
    int mode=0,rights=0,record=1,error=0;
    bool installed=false,sd=true,partial=false,inaccessible=false,processConflict=false;
    bool corrupt=false,hidden=false,stale=false,misplaced=false,denied=false;
    bool wrongTitle=false,detailError=false,unknownSystem=false,wrongSystem=false,noSpace=false;
    Result entityRc=0,countRc=0,rightsRc=0,recordsRc=0,sdIndexRc=0,internalIndexRc=0;
    Result accountRc=0,nsRc=0,metadataRc=0;
    bool sdOnly=false,internalOnly=false,entityOnly=false,invalidCount=false,missingRecordsCount=false;
    int streams=0,lastPoll=0,closed=0,nsSessions=0,requests=0;
};
inline Sim scenario;
inline bool accountUidIsValid(const AccountUid* id){return id->uid[0]||id->uid[1];}
inline Result accountInitialize(int){return scenario.accountRc;}
inline Result accountGetProfile(AccountProfile* p,AccountUid uid){p->uid=uid;return 0;}
inline Result accountProfileGet(AccountProfile* p,void*,AccountProfileBase* b){b->uid=p->uid;return 0;}
inline void accountProfileClose(AccountProfile*){}
inline void accountExit(){}
inline int appletGetAppletType(){return scenario.mode;}
inline Result pmdmntInitialize(){return 0;}
inline void pmdmntExit(){}
inline Result pmdmntGetApplicationProcessId(u64* p){*p=scenario.processConflict?13:11;return 0;}
inline Result svcGetProcessId(u64* p,int){*p=11;return 0;}
inline Result svcGetInfo(u64* h,int,int,int){*h=scenario.host;return 0;}
inline u32 hosversionGet(){return 0x170001;}
inline Result nsInitialize(){if (scenario.nsRc) return scenario.nsRc;++scenario.nsSessions;return 0;}
inline void nsExit(){--scenario.nsSessions;}
inline Result nsGetSystemDeliveryInfo(NsSystemDeliveryInfo* info){
    info->data.system_update_version=100;return scenario.unknownSystem?1:0;
}
inline Result nsGetApplicationRightsOnClient(NsApplicationRightsOnClient* table,int n,u64 id,AccountUid uid,int flags,s32* total){
    assert(id==scenario.id && uid.uid[0]==scenario.user.uid[0] && n==3 && flags==3);
    *total=scenario.record?1:0;
    table[0]={id,scenario.record==2?AccountUid{{6,77}}:uid};
    return scenario.denied?1:scenario.rightsRc;
}
inline Result nsListApplicationRecord(NsApplicationRecord* r,int n,s32 offset,s32* total){
    assert(n>=1);
    if (scenario.missingRecordsCount) return 0;
    *total=!offset && (scenario.installed||scenario.stale)?1:0;r[0].application_id=scenario.id;
    return scenario.hidden?8:scenario.recordsRc;
}
inline Result nsIsAnyApplicationEntityInstalled(u64 id,bool* found){
    assert(id==scenario.id);
    *found=scenario.installed||scenario.entityOnly;
    return scenario.entityRc;
}
inline Result nsCountApplicationContentMeta(u64 id,s32* n){
    assert(id==scenario.id);
    *n=scenario.invalidCount?-1:scenario.installed?1:0;
    return scenario.countRc;
}
inline Result nsListApplicationContentMetaStatus(u64,s32,NsApplicationContentMetaStatus* rows,s32,s32* total){
    *total=1;
    rows[0]={scenario.id+u64(scenario.wrongTitle),scenario.version,NcmContentMetaType_Application,
             scenario.sd?NcmStorageId_SdCard:NcmStorageId_BuiltInUser,scenario.rights};
    return scenario.metadataRc;
}
inline Result nsCheckApplicationLaunchVersion(u64){return 0;}
inline Result ncmInitialize(){return scenario.inaccessible?5:0;}
inline void ncmExit(){}
inline Result ncmOpenContentStorage(NcmContentStorage*,NcmStorageId id){
    assert(id==NcmStorageId_SdCard);++scenario.streams;return 0;
}
inline Result ncmContentStorageGetFreeSpaceSize(NcmContentStorage*,s64* n){*n=scenario.noSpace?0:500;return 0;}
inline Result ncmContentStorageGetTotalSpaceSize(NcmContentStorage*,s64* n){*n=1200;return 0;}
inline void ncmContentStorageClose(NcmContentStorage*){--scenario.streams;}
inline Result ncmOpenContentMetaDatabase(NcmContentMetaDatabase* db,NcmStorageId media){
    db->medium=media;++scenario.streams;return 0;
}
inline void ncmContentMetaDatabaseClose(NcmContentMetaDatabase*){--scenario.streams;}
inline Result ncmContentMetaDatabaseList(NcmContentMetaDatabase* db,s32* total,s32* written,NcmContentMetaKey* keys,
                                         s32 n,int type,u64 filter,u64 low,u64 high,int install){
    assert(low==scenario.id && high==low && filter==0 && n>=1 && install==7 && type==128);
    bool present=(scenario.installed||scenario.partial) && (db->medium==NcmStorageId_SdCard)==scenario.sd;
    present|=db->medium==NcmStorageId_SdCard?scenario.sdOnly:scenario.internalOnly;
    *total=*written=present?1:0;
    keys[0]={scenario.id,scenario.version,type,scenario.partial?1:0};
    return db->medium==NcmStorageId_SdCard?scenario.sdIndexRc:scenario.internalIndexRc;
}
inline Result ncmContentMetaDatabaseHas(NcmContentMetaDatabase*,bool* found,NcmContentMetaKey* key){
    *found=key->id==scenario.id && key->version==scenario.version && key->type==128 && key->install_type==0;return 0;
}
inline Result ncmContentMetaDatabaseGetRequiredSystemVersion(NcmContentMetaDatabase*,u32* v,NcmContentMetaKey*){
    *v=scenario.wrongSystem?101:100;return 0;
}
inline Result ncmContentMetaDatabaseListContentInfo(NcmContentMetaDatabase*,s32* n,NcmContentInfo* info,int,
                                                   NcmContentMetaKey*,s32 offset){
    *n=offset?0:2;
    info[0]={1,NcmContentType_Program,0,123,1}; info[1]={2,NcmContentType_Control,0,100,0};
    return 0;
}
inline Result ncmContentStorageHas(NcmContentStorage*,bool* found,const int*){*found=true;return 0;}
inline Result ncmContentStorageGetSizeFromContentId(NcmContentStorage*,s64* n,const int* id){
    *n=*id==1?(1LL<<32)+123:(scenario.corrupt?101:100);return 0;
}
inline void* memalign(size_t alignment,size_t n){
    assert(alignment==4096 && n==0x100000);return std::malloc(n);
}
inline Result nsRequestVerifyApplication(NsProgressAsyncResult*,u64 id,u32 flags,void* buf,size_t size){
    assert(id==scenario.id && flags==7 && buf && size==0x100000);
    ++scenario.requests;return 0;
}
inline Result nsProgressAsyncResultWait(NsProgressAsyncResult* r,u64 ns){
    assert(ns==250000000);++scenario.lastPoll;
    return r->waits++==0?KERNELRESULT(TimedOut):0;
}
inline Result nsProgressAsyncResultGetProgress(NsProgressAsyncResult*,void* buf,size_t size){
    assert(size==sizeof(NsSystemUpdateProgress));
    *static_cast<NsSystemUpdateProgress*>(buf)={33,100};return 0;
}
inline Result nsProgressAsyncResultGet(NsProgressAsyncResult*){
    if (scenario.misplaced) scenario.sd=false;
    return scenario.error;
}
inline Result nsProgressAsyncResultGetDetailResult(NsProgressAsyncResult*){return scenario.detailError?9:0;}
inline void nsProgressAsyncResultClose(NsProgressAsyncResult*){++scenario.closed;}
