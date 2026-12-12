#include "content_plan.hpp"
#ifdef __SWITCH__
#include "install_system.hpp"
#endif
#include <cstring>
namespace sv {
namespace {
// 可移植的记录核对逻辑。下载和安装分别持有独立的操作号。
Json receipt(const ContentPlan& plan,const Json& saved,const string& account,
             const string& deviceId,const string& server,const string& tokenHash,const string& task) {
    require(!plan.requiresRightsCheck && saved.at("plan")==plan.snapshot &&
            saved.at("verifiedLocal")==true && saved.value("available",true) &&
            hexId(account) && field(saved,"installUser")==account &&
            hexId(deviceId,32) && hexId(tokenHash) && field(saved,"device")==tokenHash &&
            hexId(server) && field(saved,"server")==server &&
            hexId(task,32) && field(saved,"installOperation")==task &&
            hexId(field(saved,"task"),32) && field(saved,"task")!=task,
            "配对、用户、任务或安装授权发生变化，请保留记录");
    return {{"schema",1},{"task",task},{"download",saved.at("task")},{"deviceId",deviceId},
            {"game",plan.gameId},{"identity",plan.sha},{"version",plan.version},
            {"titleId",saved.at("titleId")},{"user",account},{"server",server},{"device",tokenHash},
            {"planHash",hash(plan.snapshot.dump())},{"jobHash",hash(saved.dump())},
            {"size",plan.size},{"installedSize",plan.installedSize}};
}
bool checkReceipt(const Json& observed,const Json& expected,const ContentPlan& plan) {
    for (auto it=expected.begin();it!=expected.end();++it) {
        const auto& actual=observed.at(it.key());
        require((!it->is_number_integer() || actual.is_number_integer()) && actual==*it,
                "中断记录与本次游戏、用户或任务不符，已保留现场");
    }
    const auto& rows=observed.at("items");
    require(rows.is_array() && rows.size()==plan.parts.size(),"中断记录中的内容数量不符");
    const auto phase=field(observed,"phase");
    const bool registration=observed.at("registrationStarted").get<bool>();
    const bool known=registration ?
        phase=="registering" || phase=="registered" || phase=="metadata" ||
            phase=="announcing" || phase=="verifying" || phase=="pending" :
        phase=="allocating" || phase=="staging" || phase=="sealed" || phase=="pending";
    require(known,"安装阶段无法确认，请保留现场");
    std::set<string> seen;
    bool gap=false,registrationGap=false;
    for (size_t i=0;i<rows.size();++i) {
        const auto& item=rows.at(i);
        const auto temp=field(item,"temporary");
        const bool created=item.at("created").get<bool>();
        const bool sealed=item.at("sealed").get<bool>();
        const bool registered=item.at("registered").get<bool>();
        const bool assigned=temp!=string(32,'0');
        require(field(item,"content")==plan.parts[i].id && hexId(temp,32) && lower(temp)==temp &&
                (!assigned || (!gap && seen.insert(temp).second)) &&
                (!created || assigned) && (!sealed || created) &&
                (!registered || (registration && !registrationGap && sealed)) &&
                (!registration || sealed),"内容编号、临时记录或安装顺序不符，请保留现场");
        gap|=!sealed;
        registrationGap|=!registered;
    }
    require(!seen.empty(),"没有可核实的暂存编号");
    if (registration && (phase=="metadata" || phase=="announcing" || phase=="verifying"))
        require(!registrationGap,"内容登记尚未完成");
    return registration;
}
#ifdef __SWITCH__
void checkEnvironment() {
    require(hosversionAtLeast(17,0,0) && hosversionIsAtmosphere() &&
            appletGetAppletType()==AppletType_Application,"需要支持内容核对的完整应用模式");
    check(splInitialize(),"无法确认虚拟系统");
    u64 emu=0;
    auto rc=splGetConfig(static_cast<SplConfigItem>(65007),&emu);
    splExit();
    check(rc,"无法确认虚拟系统类型");
    require(emu==1 || emu==2,"仅允许在已确认的 emuMMC 上处理安装");
}
Json expectedReceipt(const Api& api,const User& owner,const Json& job,const ContentPlan& plan,
                     const string& taskId) {
    require(accountUidIsValid(&owner.uid) &&
            owner.key==hash("SwitchVault/v1/local-user/"+hex(&owner.uid,sizeof owner.uid)),
            "本机用户身份异常，停止处理");
    auto config=Journal(home+"/server").latest();
    require(!api.token.empty() && field(config,"token")==api.token && field(config,"pin")==api.pin &&
            field(config,"host")==api.host && config.at("port")==api.port,
            "连接信息与已保存的服务器不符，请重新测试连接");
    auto saved=Journal(home+"/download").latest();
    auto normalized=job;
    // 重启后 Transfer::load 主动清掉内存中的证明，此处只核对原始记录，不补发写入授权。
    normalized["verifiedLocal"]=true;
    require(saved==normalized,"下载记录与当前任务不符，请保留现场");
    return receipt(plan,saved,owner.key,field(config,"deviceId"),api.pin,hash(api.token),taskId);
}
void requireSource(const Api& api,const Json& job,const ContentPlan& plan) {
    const auto current=api.installIndex(job);
    require(!current.requiresRightsCheck && current.snapshot==plan.snapshot,
            "已上架的内容、设备授权或票据要求发生变化");
}
void noRightsDependency(const NcmRightsId& rights) {
    for (auto b:rights.rights_id.c) require(!b,"内容依赖数字使用权，已停止处理");
}
template<class T,void (*closeHandle)(T*)> struct Handle{
    T value{};
    bool opened=false;
    Handle()=default;
    Handle(const Handle&)=delete;
    ~Handle(){if(opened)closeHandle(&value);}
    void accept(Result rc,const string& msg){check(rc,msg);opened=true;}
};
struct ContentTarget{
    NcmContentId content{};
    NcmPlaceHolderId temp{};
    bool created=false,sealed=false,registered=false;
};
struct NcmConnection{
    NcmConnection(){check(ncmInitialize(),"主机内容管理服务不可用");}
    ~NcmConnection(){ncmExit();}
};
class SdBackend final:public InstallBackend{
    const ContentPlan& plan;
    AccountUid uid;
    Journal journal;
    NcmConnection connection;
    Handle<NcmContentStorage,ncmContentStorageClose> storage;
    Handle<NcmContentMetaDatabase,ncmContentMetaDatabaseClose> database;
    Handle<Service,serviceClose> application;
    std::vector<ContentTarget> entries;
    NcmContentMetaKey key{};
    Json state;
    std::optional<InstallRights> initialRights;
    bool inspectionPending=false;
    void checkpoint(const char* phase){
        state["phase"]=phase;
        state["items"]=Json::array();
        for(const auto& e:entries){
            state["items"].push_back({{"content",hex(&e.content,sizeof e.content)},
                {"temporary",hex(&e.temp,sizeof e.temp)},{"created",e.created},
                {"sealed",e.sealed},{"registered",e.registered}});
        }
        journal.put(state);
    }
    void ensureUnused(const NcmContentId& content){
        bool found=false;
        check(ncmContentStorageHas(&storage.value,&found,&content),"无法核实内容是否冲突");
        require(!found,"存在相同内容，已拦截覆盖");
    }
    void ensureMetaAbsent(){
        bool found=false;
        check(ncmContentMetaDatabaseHas(&database.value,&found,&key),"无法核实本体版本是否已存在");
        require(!found,"本体元数据已存在，已停止提交");
    }
    string temporaryPath(size_t index){
        char path[FS_MAX_PATH]{};
        check(ncmContentStorageGetPlaceHolderPath(&storage.value,path,sizeof path,&entries.at(index).temp),
              "无法核对 SD 暂存对象");
        require(strnlen(path,sizeof path)<sizeof path && *path,"临时内容路径错误");
        return path;
    }
public:
    SdBackend(const ContentPlan& p,const User& owner,const string& task,const Json& job)
        :plan(p),uid(owner.uid),journal(installationRecord()),entries(p.parts.size()){
        require(journal.latest().is_null(),"存在未核实的系统安装记录，请先核实");
        checkEnvironment();
        key.id=plan.title;key.version=plan.version;key.type=NcmContentMetaType_Application;
        key.install_type=NcmContentInstallType_Full;
        storage.accept(ncmOpenContentStorage(&storage.value,NcmStorageId_SdCard),"SD 内容存储不可用");
        database.accept(ncmOpenContentMetaDatabase(&database.value,NcmStorageId_SdCard),"SD 版本索引不可用");
        application.accept(nsGetApplicationManagerInterface(&application.value),"当前启动模式无法登记游戏");
        state=job;
        require(field(state,"task")==task && field(state,"user")==owner.key,"安装记录身份不一致");
        state["registrationStarted"]=false;
        for(size_t i=0;i<entries.size();i++){
            auto raw=decodeHex(p.parts.at(i).id);
            require(raw.size()==sizeof(NcmContentId),"内容编号错误");
            std::memcpy(&entries[i].content,raw.data(),raw.size());
        }
    }
    uint32_t preflight(Count needed)override{
        // 若第二次查询失败，不可用旧结果继续注册或抹掉中断记录。
        inspectionPending=true;
        auto report=inspectInstall(plan.title,uid,plan.version,needed);
        require(!plan.requiresRightsCheck && report.canStage(),report.reason());
        require(!initialRights || *initialRights==report.rights,"账户权利记录已变化，请保留现场");
        initialRights=report.rights;
        ensureMetaAbsent();
        for(const auto& item:entries)ensureUnused(item.content);
        inspectionPending=false;
        return *report.systemVersion;
    }
    void begin(size_t i)override{
        auto& entry=entries.at(i);
        require(!entry.created,"重复的暂存对象");
        check(ncmContentStorageGeneratePlaceHolderId(&storage.value,&entry.temp),"无法生成 SD 临时编号");
        require(hex(&entry.temp,sizeof entry.temp)!=string(32,'0'),"无效的 SD 临时编号");
        bool found=false;
        check(ncmContentStorageHasPlaceHolder(&storage.value,&found,&entry.temp),"无法检查临时编号是否已占用");
        require(!found,"此临时编号已存在，拒绝使用");
        checkpoint("allocating");
        check(ncmContentStorageCreatePlaceHolder(&storage.value,&entry.content,&entry.temp,plan.parts.at(i).size),
              "无法预留 SD 空间");
        entry.created=true;
        checkpoint("staging");
    }
    void append(size_t i,Count at,const string& b)override{
        auto& t=entries.at(i);
        require(t.created && !t.sealed && !t.registered,"暂存对象不可写");
        check(ncmContentStorageWritePlaceHolder(&storage.value,&t.temp,at,b.data(),b.size()),
              "系统拒绝写入 SD 临时内容");
    }
    void seal(size_t i)override{
        auto& t=entries.at(i);
        check(ncmContentStorageFlushPlaceHolder(&storage.value),"系统未确认写入完成");
        s64 actual=0;
        check(ncmContentStorageGetSizeFromPlaceHolderId(&storage.value,&actual,&t.temp),"临时对象长度查询失败");
        require(actual>0 && Count(actual)==plan.parts.at(i).size,"临时对象长度错误");
        // 不导入票据，不把未知返回码当作无需授权。
        NcmRightsId rights{};
        check(ncmContentStorageGetRightsIdFromPlaceHolderId(&storage.value,&rights,&t.temp,FsContentAttributes_All),
              "无法确认原始内容的授权要求");
        noRightsDependency(rights);
        if(plan.parts.at(i).type==1){
            u64 program=0;
            check(fsGetProgramId(&program,temporaryPath(i).c_str(),FsContentAttributes_All),"系统未能识别程序");
            require(program==plan.title,"程序标识不符或包含多个可执行应用");
        }
        t.sealed=true;
        checkpoint("sealed");
    }
    Bytes systemMetadata()override{
        require(entries.front().sealed,"元数据还未完成校验");
        Handle<FsFileSystem,fsFsClose> fs;
        fs.accept(fsOpenFileSystemWithId(&fs.value,0,FsFileSystemType_ContentMeta,
                    temporaryPath(0).c_str(),FsContentAttributes_All),"主机无法验证本体元数据");
        Handle<FsDir,fsDirClose> root;
        root.accept(fsFsOpenDirectory(&fs.value,"/",FsDirOpenMode_ReadFiles|FsDirOpenMode_ReadDirs,&root.value),
                    "读取元数据目录失败");
        FsDirectoryEntry entriesOnDisk[2]{};
        s64 count=0;
        check(fsDirRead(&root.value,&count,2,entriesOnDisk),"读取元数据列表失败");
        auto& entry=entriesOnDisk[0];
        require(count==1 && entry.type==FsDirEntryType_File && strnlen(entry.name,sizeof entry.name)<sizeof entry.name,
                "清单文件数量不符");
        string name=entry.name;
        require(name.size()>5 && name.size()<128 && name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_.-")==string::npos &&
                name.substr(name.size()-5)==".cnmt","本体清单文件名不符合要求");
        Handle<FsFile,fsFileClose> f;
        f.accept(fsFsOpenFile(&fs.value,("/"+name).c_str(),FsOpenMode_Read,&f.value),"读取二进制清单失败");
        s64 size=0;u64 got=0;
        check(fsFileGetSize(&f.value,&size),"获取二进制清单大小失败");
        require(size>0 && size<=1024*1024,"二进制清单长度不正确");
        Bytes data(size);
        check(fsFileRead(&f.value,0,data.data(),size,FsReadOption_None,&got),"读取二进制清单失败");
        require(got==data.size(),"二进制清单未读完");
        return data;
    }
    void publish(size_t i)override{
        require(std::all_of(entries.begin(),entries.end(),[](const auto& e){return e.sealed;}),
                "存在未通过校验的内容");
        auto& t=entries.at(i);
        state["registrationStarted"]=true;
        checkpoint("registering");
        ensureUnused(t.content);
        check(ncmContentStorageRegister(&storage.value,&t.content,&t.temp),"注册本体内容失败");
        t.registered=true;
        checkpoint("registered");
        s64 size=0;
        check(ncmContentStorageGetSizeFromContentId(&storage.value,&size,&t.content),"未确认已注册内容大小");
        require(size>0 && Count(size)==plan.parts[i].size,"注册后内容大小不符");
    }
    void commitMeta(const Bytes& record)override{
        ensureMetaAbsent();
        checkpoint("metadata");
        check(ncmContentMetaDatabaseSet(&database.value,&key,record.data(),record.size()),"写入本体索引失败");
        check(ncmContentMetaDatabaseCommit(&database.value),"系统提交本体索引失败");
        Bytes actual(record.size());
        u64 got=0;
        check(ncmContentMetaDatabaseGet(&database.value,&key,&got,actual.data(),actual.size()),"未能复核本体索引");
        require(got==record.size() && actual==record,"本体索引回读不符");
    }
    void announce()override{
        // NS IApplicationManagerInterface::PushApplicationRecord。仅本次新建的本地 SD 本体。
        struct Request {u8 event;u8 pad[7];u64 id;} input{1,{},plan.title};
        struct StorageRecord {NcmContentMetaKey key;u8 storage;u8 pad[7];} record{key,NcmStorageId_SdCard,{}};
        static_assert(sizeof(Request)==16 && sizeof(StorageRecord)==24);
        checkpoint("announcing");
        Result rc=serviceDispatchIn(&application.value,16,input,
            .buffer_attrs={SfBufferAttr_In|SfBufferAttr_HipcMapAlias},
            .buffers={{&record,sizeof(record)}});
        check(rc,"系统应用列表尚未确认安装");
        checkpoint("verifying");
    }
    bool rollbackTemporary()noexcept override{
        if(inspectionPending) return false;
        bool cleared=true,registered=false;
        for(auto& e:entries){
            if(e.registered){registered=true;continue;}
            bool exists=false;
            const NcmPlaceHolderId empty{};
            if(!std::memcmp(&empty,&e.temp,sizeof e.temp))continue;
            if(R_FAILED(ncmContentStorageHasPlaceHolder(&storage.value,&exists,&e.temp))){cleared=false;continue;}
            if (!exists) continue;
            // 仅当前进程亲自完成 Create 的对象可清理。重放日志绝不授予删除权限。
            if(!e.created || R_FAILED(ncmContentStorageDeletePlaceHolder(&storage.value,&e.temp)) ||
               R_FAILED(ncmContentStorageHasPlaceHolder(&storage.value,&exists,&e.temp)) || exists) cleared=false;
        }
        try{
            auto saved=journal.latest();
            if (saved.is_null()) return cleared && !registered && !state.at("registrationStarted").get<bool>();
            require(field(saved,"task")==field(state,"task"),"安装记录冲突");
            if(!registered && cleared && !state.at("registrationStarted").get<bool>()) {
                ensureMetaAbsent();
                for (const auto& entry:entries) ensureUnused(entry.content);
                auto info=inspectInstall(plan.title,uid,plan.version);
                require(info.canStage() && initialRights && info.rights==*initialRights &&
                        journal.latest()==saved,"系统记录或账户权利无法确认，保留现场");
                journal.put(nullptr);
            } else checkpoint("pending");
        }catch(...){cleared=false;}
        return cleared;
    }
};

// 只读检查任务涉及的精确内容集合，绝不从上次日志重建写入或删除操作。
void checkScene(const ContentPlan& plan,const Json& record,bool registration) {
    NcmConnection ncm;
    Handle<NcmContentStorage,ncmContentStorageClose> storage;
    Handle<NcmContentMetaDatabase,ncmContentMetaDatabaseClose> database;
    storage.accept(ncmOpenContentStorage(&storage.value,NcmStorageId_SdCard),"无法复查 SD 内容存储");
    database.accept(ncmOpenContentMetaDatabase(&database.value,NcmStorageId_SdCard),"无法复查 SD 内容索引");
    NcmContentMetaKey key{};
    key.id=plan.title;key.version=plan.version;key.type=NcmContentMetaType_Application;
    key.install_type=NcmContentInstallType_Full;
    bool hasMeta=false;
    check(ncmContentMetaDatabaseHas(&database.value,&hasMeta,&key),"本体版本索引待核实");
    require(hasMeta==registration,"本体索引与日志阶段不符，已保留现场");
    std::map<string,const ContentPart*> remaining;
    for (size_t i=0;i<plan.parts.size();++i) {
        const auto& part=plan.parts.at(i);
        remaining.emplace(part.id,&part);
        auto placeholder=field(record.at("items").at(i),"temporary");
        if (placeholder!=string(32,'0')) {
            NcmPlaceHolderId id{};
            auto raw=decodeHex(placeholder);
            require(raw.size()==sizeof id,"无效的占位编号");
            std::memcpy(&id,raw.data(),sizeof id);
            bool present=false;
            check(ncmContentStorageHasPlaceHolder(&storage.value,&present,&id),"无法确认占位记录");
            require(!present,"存在未处理的 SD 占位对象，已保留现场。请勿手动删除。");
        }
        NcmContentId content{};
        auto raw=decodeHex(part.id);
        require(raw.size()==sizeof content,"无效的内容编号");
        std::memcpy(&content,raw.data(),sizeof content);
        bool present=false;
        check(ncmContentStorageHas(&storage.value,&present,&content),"无法复查内容编号");
        require(present==registration,"实际内容与任务登记阶段不一致，已保留现场");
        if (registration) {
            s64 size=0;
            check(ncmContentStorageGetSizeFromContentId(&storage.value,&size,&content),"内容长度待核实");
            require(size>0 && Count(size)==part.size,"内容长度与安装计划不符");
            NcmRightsId rights{};
            check(ncmContentStorageGetRightsIdFromContentId(&storage.value,&rights,&content,FsContentAttributes_All),
                  "无法复查已注册内容的授权要求");
            noRightsDependency(rights);
        }
    }
    if (!registration) return;
    // 仅凭相同 Title ID 和版本不足以证明所装内容是本次任务的文件。
    for (s32 at=0;;) {
        NcmContentInfo rows[16]{};
        s32 count=0;
        check(ncmContentMetaDatabaseListContentInfo(&database.value,&count,rows,16,&key,at),"读取内容索引失败");
        require(count>=0 && count<=16 && size_t(count)<=remaining.size(),"内容索引数量不符");
        if (!count) break;
        for (int j=0;j<count;++j) {
            const auto& item=rows[j];
            auto found=remaining.find(hex(&item.content_id,sizeof item.content_id));
            require(found!=remaining.end() && found->second->type==item.content_type &&
                    found->second->size==((Count(item.size_high)<<32)|item.size_low),"已安装内容与清单不符");
            remaining.erase(found);
        }
        at+=count;
    }
    require(remaining.empty(),"已安装的内容索引不完整");
}
void releaseLock(const Json& observed) {
    auto journal=installationRecord();
    require(journal.latest()==observed,"安装日志已变化，继续保留现场");
    journal.put(nullptr);
}
void checkResult(const ContentPlan& plan,const InstallReport& report,const Json& record,AccountUid uid) {
    require(!plan.requiresRightsCheck && report.verified() && report.applicationId==plan.title &&
            report.actualVersion==plan.version,"应用记录或账户权利仍待核实");
    // 即使查询返回空记录，也要逐项检查已登记对象的实际 RightsId。
    checkScene(plan,record,true);
    const auto local=checkInstalled(plan.title);
    require(local.known && local.installed && local.sd && local.version==plan.version,
            "版本或存储位置已变化，保留记录待核实");
    const auto latest=inspectInstall(plan.title,uid,plan.version);
    require(latest.canVerify() && latest.rights==report.rights,
            "核实期间主机状态或账户权利发生变化，保留记录");
}
#endif
}
#ifdef __SWITCH__
// 空返回表示确证中断发生在注册前，系统现场为空，已解除逻辑锁。不会继续安装。
std::optional<InstallReport> reviewInterruptedSd(const Api& api,const Json& job,const User& owner,
                                                const Json& record,const InstallProgress& progress) {
    checkEnvironment();
    require(installationRecord().latest()==record,"当前日志与启动时记录不一致");
    const auto plan=ContentPlan::parse(job.at("plan"),job);
    const auto expected=expectedReceipt(api,owner,job,plan,field(record,"task"));
    const bool registration=checkReceipt(record,expected,plan);
    requireSource(api,job,plan);
    if (!registration) {
        checkScene(plan,record,false);
        require(expectedReceipt(api,owner,job,plan,field(record,"task"))==expected,"任务已变化");
        const auto report=inspectInstall(plan.title,owner.uid,plan.version);
        require(report.canStage(),"主机账户或未登记状态仍待核实，请保留现场");
        releaseLock(record);
        return std::nullopt;
    }
    checkScene(plan,record,true);
    auto result=verifyInstalled(plan.title,owner.uid,plan.version,[&](Count n,Count total){
        progress("系统复核",n,total);
    });
    if (result.verified()) {
        requireSource(api,job,plan);
        require(expectedReceipt(api,owner,job,plan,field(record,"task"))==expected,"任务已变化");
        checkResult(plan,result,record,owner.uid);
        releaseLock(record);
    }
    return result;
}
InstallReport installSd(const Api& api,const Json& job,const User& user,
                        const InstallProgress& progress,const string& taskId) {
    require(api.pin==field(job,"server") && hash(api.token)==field(job,"device") &&
            user.key==field(job,"installUser") && job.at("verifiedLocal")==true,
            "账户或设备已变化，请重新核对任务");
    auto plan=ContentPlan::parse(job.at("plan"),job);
    require(!plan.requiresRightsCheck,"无法离线确认本体使用许可，已停止安装");
    auto expected=expectedReceipt(api,user,job,plan,taskId);
    auto checkSource=[&]{
        requireSource(api,job,plan);
        require(expectedReceipt(api,user,job,plan,taskId)==expected,"安装前本机任务已更改");
    };
    {
        SdBackend backend(plan,user,taskId,expected);
        InstallTransaction{plan,home}.run(backend,checkSource,progress);
    }
    progress("系统复核",0,0);
    auto result=verifyInstalled(plan.title,user.uid,plan.version,[&](Count n,Count total){
        progress("系统复核",n,total);
    });
    if(result.verified()){
        const auto record=installationRecord().latest();
        require(checkReceipt(record,expected,plan),"本体未进入登记阶段");
        checkSource();
        checkResult(plan,result,record,user.uid);
        releaseLock(record);
    }
    return result;
}
#endif
}
