#include "device.hpp"
#include <zlib.h>

namespace sv {
namespace {
string idOf(u64 id) {
    char result[17]{};
    std::snprintf(result,sizeof result,"%016llX",(unsigned long long)id);
    return result;
}
string userKey(AccountUid uid) {
    return hash("SwitchVault/v1/local-user/"+hex(&uid,sizeof uid));
}
template<size_t N>
string bounded(const char (&buffer)[N],string fallback="") {
    string s(buffer,strnlen(buffer,N));
    if (s.empty()) return fallback;
    try { auto valid=Json(s).dump();return s; }
    catch (...) { return fallback; }
}
void eachSave(const std::function<void(const FsSaveDataInfo&)>& consume) {
    FsSaveDataInfoReader reader{};
    check(fsOpenSaveDataInfoReader(&reader,FsSaveDataSpaceId_User),"无法列出存档");
    try {
        for (;;) {
            FsSaveDataInfo block[16]{};
            s64 n=0;
            check(fsSaveDataInfoReaderRead(&reader,block,16,&n),"读取存档索引失败");
            if (!n) break;
            for (s64 i=0;i<n;i++) {
                auto& entry=block[i];
                if (entry.save_data_space_id==FsSaveDataSpaceId_User &&
                    entry.save_data_rank==FsSaveDataRank_Primary && !entry.save_data_index &&
                    entry.application_id && !entry.system_save_data_id &&
                    (entry.save_data_type==FsSaveDataType_Account || entry.save_data_type==FsSaveDataType_Device))
                    consume(entry);
            }
        }
    } catch (...) {
        fsSaveDataInfoReaderClose(&reader);
        throw;
    }
    fsSaveDataInfoReaderClose(&reader);
}
string titleName(NacpStruct& nacp,const string& fallback) {
    // HOS 21+ 的 TitlesDataFormat 位于 0x3215，格式 1 使用原始 DEFLATE。
    auto* bytes=reinterpret_cast<u8*>(&nacp);
    if (hosversionAtLeast(21,0,0) && bytes[0x3215]) {
        if (bytes[0x3215]!=1) return fallback;
        auto n=unsigned(bytes[0])+(unsigned(bytes[1])<<8);
        if (!n || n>0x2ffe) return fallback;
        Bytes names(32*sizeof(NacpLanguageEntry));
        z_stream input{};
        input.next_in=bytes+2; input.avail_in=n;
        input.next_out=names.data(); input.avail_out=names.size();
        if (inflateInit2(&input,-MAX_WBITS)!=Z_OK) return fallback;
        auto code=inflate(&input,Z_FINISH);
        inflateEnd(&input);
        if (code!=Z_STREAM_END || input.total_out<0x3000) return fallback;
        std::memcpy(bytes,names.data(),0x3000);
        bytes[0x3215]=0;
    }
    auto* entries=reinterpret_cast<NacpLanguageEntry*>(&nacp);
    if (*entries[15].name) return bounded(entries[15].name,fallback);
    NacpLanguageEntry* lang=nullptr;
    if (R_SUCCEEDED(nacpGetLanguageEntry(&nacp,&lang)) && lang) return bounded(lang->name,fallback);
    return fallback;
}
void exclusive() {
    require(appletGetAppletType()==AppletType_Application,
            "请关闭游戏，再按住 R 启动另一款游戏进入 hbmenu，使用完整应用模式");
    check(pmdmntInitialize(),"无法确认游戏已关闭");
    u64 foreground=0,self=0;
    Result rc=pmdmntGetApplicationProcessId(&foreground);
    pmdmntExit();
    check(rc,"无法核对前台进程");
    check(svcGetProcessId(&self,CUR_PROCESS_HANDLE),"无法确认客户端进程");
    require(foreground && self==foreground,"请先完全关闭游戏");
}
}
void check(Result rc,const string& what) {
    if (R_FAILED(rc)) {
        char code[24]{};
        std::snprintf(code,sizeof code," (0x%08X)",unsigned(rc));
        throw std::runtime_error(what+code);
    }
}
Count sdFree() {
    auto* fs=fsdevGetDeviceFileSystem("sdmc");
    require(fs!=nullptr,"SD 卡未挂载");
    s64 bytes=0;
    check(fsFsGetFreeSpace(fs,"/",&bytes),"读取 SD 卡容量失败");
    require(bytes>=0,"SD 卡容量异常");
    return bytes;
}
string hos() {
    auto v=hosversionGet();
    string label=to_string(HOSVER_MAJOR(v))+"."+to_string(HOSVER_MINOR(v))+"."+to_string(HOSVER_MICRO(v));
    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysFirmwareVersion fw{};
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw))) label=bounded(fw.display_version,label);
        setsysExit();
    }
    string platform;
    // Atmosphère ExosphereApiVersion 与 ExosphereEmummcType，只读查询。
    if (R_SUCCEEDED(splInitialize())) {
        u64 ams=0,emu=0;
        if (R_SUCCEEDED(splGetConfig(static_cast<SplConfigItem>(65000),&ams))) {
            platform="  ·  AMS "+to_string((ams>>56)&255)+"."+to_string((ams>>48)&255)+"."+to_string((ams>>40)&255);
            if (R_SUCCEEDED(splGetConfig(static_cast<SplConfigItem>(65007),&emu)))
                platform+=emu?"  ·  emuMMC":"  ·  sysMMC";
        }
        splExit();
    }
    if (platform.empty()) platform="  ·  AMS 未知";
    return "HOS "+label+platform+(appletGetAppletType()==AppletType_Application?"  ·  完整应用":"  ·  小程序模式");
}
Installation checkInstalled(u64 app) {
    Installation found;
    for (s32 offset=0;offset<4096;) {
        NsApplicationContentMetaStatus entries[16]{};
        s32 n=0;
        if (R_FAILED(nsListApplicationContentMetaStatus(app,offset,entries,16,&n))) return {};
        found.known=true;
        if (!n) break;
        for (s32 i=0;i<n;i++) {
            const auto& entry=entries[i];
            if (entry.application_id!=app || entry.meta_type!=NcmContentMetaType_Application) continue;
            found.installed=true;
            found.sd=entry.storageID==NcmStorageId_SdCard;
            found.version=entry.version;
            return found;
        }
        offset+=n;
        if (n<16) break;
    }
    return found;
}
string Game::picture() const {
    auto data=std::make_unique<NsApplicationControlData>();
    u64 size=0;
    if (R_FAILED(nsGetApplicationControlData(NsApplicationControlSource_Storage,app,data.get(),sizeof(*data),&size)) ||
        size<=sizeof(NacpStruct) || size>sizeof(*data)) return {};
    return string(reinterpret_cast<char*>(data->icon),size-sizeof(NacpStruct));
}
Target Game::target(const User& user,const string& profile,const string& pin) const {
    auto it=owners.find(user.key);
    require(it!=owners.end(),shared?"设备共享档仅供识别，不能写入":"请先用此用户进入游戏保存一次");
    return {user.key,profile,id,title,version,idOf(it->second.save_data_id),pin};
}
Device::Device() {
    accounts=R_SUCCEEDED(accountInitialize(AccountServiceType_Application));
    ns=R_SUCCEEDED(nsInitialize());
    net=R_SUCCEEDED(socketInitializeDefault());
}
Device::~Device() {
    if (net) socketExit();
    if (ns) nsExit();
    if (accounts) accountExit();
}
void Device::enumerate() {
    users.clear();games.clear();diagnostics.clear();
    require(accounts,"无法访问账户，请以完整应用模式启动");
    AccountUid all[ACC_USER_LIST_SIZE]{};
    s32 count=0;
    check(accountListAllUsers(all,ACC_USER_LIST_SIZE,&count),"获取本机用户失败");
    for (s32 i=0;i<count;i++) {
        if (!accountUidIsValid(&all[i])) continue;
        User user{all[i],userKey(all[i]),"本机用户 "+to_string(i+1)};
        AccountProfile profile{};
        if (R_SUCCEEDED(accountGetProfile(&profile,all[i]))) {
            AccountProfileBase base{};
            if (R_SUCCEEDED(accountProfileGet(&profile,nullptr,&base))) user.name=bounded(base.nickname,user.name);
            accountProfileClose(&profile);
        }
        users.push_back(user);
    }
    std::map<u64,Game> catalog;
    eachSave([&](const FsSaveDataInfo& item){
        auto& game=catalog[item.application_id];
        if (item.save_data_type==FsSaveDataType_Device) game.shared=true;
        else if (accountUidIsValid(&item.uid)) game.owners[userKey(item.uid)]=item;
    });
    if (ns) {
        NsApplicationRecord records[32]{};
        for (int off=0;off<8192;) {
            s32 n=0;
            if (R_FAILED(nsListApplicationRecord(records,32,off,&n))) {
                diagnostics="安装列表不可用，仅显示存档";
                break;
            }
            for (int i=0;i<n;i++) if (records[i].application_id) catalog.try_emplace(records[i].application_id);
            if (n<32) break;
            off+=n;
        }
    } else diagnostics="无法访问游戏列表，仅显示存档标识";
    auto info=std::make_unique<NsApplicationControlData>();
    // 复用枚举时已经读入的压缩图标，超出预算的部分按需读取。
    size_t iconBudget=4*1024*1024;
    for (auto& [app,g]:catalog) {
        g.app=app;g.id=idOf(app);g.title=g.id;
        u64 size=0;
        if (ns) {
            g.installed=checkInstalled(app);
            if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage,app,info.get(),sizeof(*info),&size)) &&
                size>=sizeof(NacpStruct)) {
                g.title=singleLine(titleName(info->nacp,g.id));
                if (g.title.empty()) g.title=g.id;
                g.version=singleLine(bounded(info->nacp.display_version));
                auto length=size-sizeof(NacpStruct);
                if (length && length<=sizeof(info->icon) && length<=iconBudget) {
                    g.icon.assign(reinterpret_cast<const char*>(info->icon),length);
                    iconBudget-=length;
                }
            }
        }
        games.push_back(std::move(g));
    }
    std::stable_sort(games.begin(),games.end(),[](const Game& a,const Game& b){
        if (a.owners.empty()!=b.owners.empty()) return !a.owners.empty();
        return a.title<b.title;
    });
}
Mount mountSave(const Target& t,const User& user) {
    return [t,user](Access access,Action action) {
        const bool write=access==Access::Write;
        exclusive();
        require(user.key==t.user && userKey(user.uid)==t.user && accountUidIsValid(&user.uid) &&
                hexId(t.id,16) && t.id!="010000000000F000","用户或游戏不符，禁止操作");
        u64 app=std::stoull(t.id,nullptr,16);
        int count=0;
        u64 saveId=0;
        eachSave([&](const FsSaveDataInfo& item){
            if (item.application_id==app && item.save_data_type==FsSaveDataType_Account &&
                userKey(item.uid)==t.user && idOf(item.save_data_id)==t.saveDataId) {
                ++count;
                saveId=item.save_data_id;
            }
        });
        require(count==1,"原目标已更改，无法继续");
        // HOS 23.0.1 的只读存档挂载不支持 GetTotalSpace (0x0031C602)。
        // 备份与写后复核不需要容量。恢复必须读取与本次存档编号对应的实际数据区配额。
        Count capacity=0;
        if (access!=Access::Inspect) {
            FsSaveDataExtraData extra{};
            auto rc=fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&extra,sizeof extra,
                                                                       FsSaveDataSpaceId_User,saveId);
            if (R_FAILED(rc)) {
                extra={};
                rc=fsReadSaveDataFileSystemExtraData(&extra,sizeof extra,saveId);
            }
            check(rc,"无法读取目标存档配额，已停止导入");
            const auto& attr=extra.attr;
            require(attr.application_id==app && userKey(attr.uid)==t.user &&
                    attr.save_data_type==FsSaveDataType_Account && attr.save_data_rank==FsSaveDataRank_Primary &&
                    !attr.save_data_index && !attr.system_save_data_id && extra.data_size>0,
                    "无法核实目标存档身份或可用配额，已停止导入");
            capacity=Count(extra.data_size);
        }
        require(!fsdevGetDeviceFileSystem("svsave"),"存档正在使用，请稍后重试");
        check(write ? fsdevMountSaveData("svsave",app,user.uid) : fsdevMountSaveDataReadOnly("svsave",app,user.uid),
              "挂载失败，请检查游戏是否关闭");
        try {
            auto* fs=fsdevGetDeviceFileSystem("svsave");
            require(fs!=nullptr,"挂载点不可用");
            action("svsave:/",capacity);
            if (write) check(fsdevCommitDevice("svsave"),"提交存档失败");
        } catch (...) {
            fsdevUnmountDevice("svsave");
            throw;
        }
        require(!fsdevUnmountDevice("svsave"),"卸载失败，请重新启动客户端");
    };
}
}
