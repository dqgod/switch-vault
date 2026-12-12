#include "api.hpp"
#include <iostream>

using namespace sv;

template <class F>
void expectFailure(F f, const string& fragment) {
    try { f(); }
    catch (const std::exception& ex) {
        require(string(ex.what()).find(fragment)!=string::npos, ex.what());
        return;
    }
    throw std::runtime_error("期望的拒绝没有发生");
}

// S1-01 在同一台隔离设备上，使用两个独立的本机用户和同名的玩家档案。
// 使用单独的游戏，避免共享档案的并发、恢复和撤权用例影响版本号。
void checkSameDevice(const Api& local,const Api& other) {
    const string title="010000000000D000";
    auto create=[&](const string& user,const string& saveId) {
        auto profile=local.request("POST","/profiles",{{"name","同名测试玩家"}});
        Target t{hash(user),field(profile,"id"),title,"合成进度测试","2.1",saveId,local.pin};
        local.request("PUT","/bindings",{{"userId",t.user},{"profileId",t.profile}});
        return t;
    };
    const auto a=create("s1-local-a","0000000000000011");
    const auto b=create("s1-local-b","0000000000000012");
    require(a.user!=b.user && a.profile!=b.profile,"同名档案标识重复");
    auto submit=[&](const Target& t,const string& root,const string& note) {
        auto tree=scan(root);
        auto path=root+".zip";
        pack(root,path,tree,tree.manifest(t.id,t.version,note));
        return local.upload(t,path,note,operation(),false);
    };
    auto first=submit(a,"s1-a1","甲进城前");
    auto second=submit(a,"s1-a2","甲结局一");
    auto third=submit(b,"s1-b1","乙山路中");
    auto wrong=a;
    wrong.profile=b.profile;
    expectFailure([&]{local.upload(wrong,"s1-a1.zip","甲进城前",operation(),false);},"绑定已变化");
    require(other.request("GET","/saves?titleId="+title).empty(),"未共享的存档对另一设备可见");
    std::cout<<"CHECK_S1_RENAME"<<std::endl;
    string answer;
    require(bool(std::cin>>answer) && answer=="continue","同名档案改名检查中断");
    auto profiles=local.request("GET","/profiles");
    auto history=[&](const Target& t,const string& renamed) {
        require(field(local.binding(t.user),"profileId")==t.profile,"改名导致本机用户绑定变化");
        require(std::any_of(profiles.begin(),profiles.end(),[&](const Json& p) {
            return field(p,"id")==t.profile && field(p,"name")==renamed;
        }),"改名后档案身份不符");
        return local.request("GET","/saves?profileId="+t.profile+"&saveType=account&titleId="+title);
    };
    auto left=history(a,"已改名玩家甲"),right=history(b,"已改名玩家乙");
    require(left.size()==2 && right.size()==1,"按玩家查询时版本数量不符");
    std::set<string> contents;
    auto verify=[&](const Json& row,const Json& original,const string& root,int version) {
        require(row.at("id")==original.at("id") && row.at("version")==version &&
                row.at("profileId")==original.at("profileId") && row.at("deviceId")==first.at("deviceId") &&
                row.at("note")==original.at("note") && row.at("archiveSha256")==fileHash(root+".zip"),
                "改名后存档记录、版本、备注或归属发生变化");
        const auto received=root+"-received.zip";
        local.archive(row,received);
        auto restored=inspect(received,title);
        require(restored.nodes==scan(root).nodes && contents.insert(restored.identity()).second,
                "取回内容重复或与原始进度不符");
    };
    verify(left.at(1),first,"s1-a1",1);
    verify(left.at(0),second,"s1-a2",2);
    verify(right.at(0),third,"s1-b1",1);
    std::cout<<"OK S1-01 same device, two renamed profiles, independent A v1/v2 and B v1 ZIPs, wrong binding refused"<<std::endl;
}

int main() try {
    // This executable cannot be aimed at a remote host. Only the isolated
    // companion process passes the one-time code over stdin.
    int port,unused,checkExpiry;
    string pin,code;
    require(bool(std::cin>>port>>pin>>code>>unused>>checkExpiry),"缺少隔离环境");
    Api api{"127.0.0.1",port,"",""};
    Api offline=api;
    offline.port=unused;
    expectFailure([&]{offline.probe();},"无法连接服务器");
    std::cout<<"OK wrong loopback port refused before authentication"<<std::endl;
    require(api.probe()==pin,"探测指纹不符");
    api.pin=pin;
    Api wrong=api;
    wrong.pin=hash("changed");
    Json pair{{"name","隔离测试机"},{"code",code}};
    expectFailure([&]{wrong.request("POST","/devices/pair",pair);},"指纹");
    require(code.size()==6 && code.find_first_not_of("0123456789")==string::npos,"隔离配对码格式错误");
    string expired;
    if (checkExpiry) {
        expired=code;
        expectFailure([&]{api.request("POST","/devices/pair",pair);},"配对码已过期，请在网页重新生成");
        std::cout<<"CHECK_EXPIRED_PAIR"<<std::endl;
        require(bool(std::cin>>code) && code.size()==6 && code!=expired &&
                code.find_first_not_of("0123456789")==string::npos,"未收到新的隔离配对码");
        pair["code"]=code;
        std::cout<<"OK expired code received distinct expiry and reissue prompt"<<std::endl;
    }
    string incorrect=code;
    do {incorrect.back()=char('0'+(incorrect.back()-'0'+1)%10);} while(incorrect==expired);
    auto invalid=pair;
    invalid["code"]=incorrect;
    expectFailure([&]{api.request("POST","/devices/pair",invalid);},"配对码错误");
    auto device=api.request("POST","/devices/pair",pair);
    api.token=field(device,"token");
    require(hexId(api.token),"隔离服务器未签发有效设备凭据");
    expectFailure([&]{api.request("POST","/devices/pair",pair);},"配对码已使用，现已失效。请在网页重新生成");
    std::cout<<"OK distinct errors for incorrect six-digit and already used pairing codes"<<std::endl;
    // 用已在原服务器认证成功的客户端，仅改变端口。保留真实测试令牌和原证书指纹。
    require(api.request("GET","/profiles").is_array(),"设备凭据未通过受保护接口验证");
    Api rotated=api;
    std::cout<<"CHECK_ROTATED_TLS"<<std::endl;
    require(bool(std::cin>>rotated.port) && rotated.port!=port && rotated.port!=unused,"换证端口无效");
    expectFailure([&]{rotated.request("GET","/profiles");},"证书指纹已变化");
    string checked;
    require(bool(std::cin>>checked) && checked=="continue","未完成换证端点核验");
    auto profile=api.request("POST","/profiles",{{"name","隔离档案"}});
    Target t{hash("local-user"),field(profile,"id"),"0100123456789000",
             "中文游戏","1.0","0000000000000001",pin};
    api.request("PUT","/bindings",{{"userId",t.user},{"profileId",t.profile}});
    require(field(api.binding(t.user),"profileId")==t.profile,"绑定不符");
    std::cout<<"OK TLS pin, single-use pairing, device and profile binding"<<std::endl;

    const Tree incoming=scan("progress");
    pack("progress","first.zip",incoming,incoming.manifest(t.id,t.version,"进城前"));
    auto key=operation();
    auto first=api.upload(t,"first.zip","进城前",key,false);
    auto repeat=api.upload(t,"first.zip","进城前",key,false);
    require(first.at("version")==1 && first.at("id")==repeat.at("id") &&
            first.at("archiveSha256")==fileHash("first.zip"),"重试产生了重复版本或摘要不符");
    expectFailure([&]{api.upload(t,"first.zip","不同备注",key,false);},"操作编号");
    const string group="/saves?profileId="+t.profile+"&saveType=account&titleId="+t.id;
    auto saves=api.request("GET",group);
    require(saves.size()==1 && saves.at(0).at("note")=="进城前","历史查询不一致");
    api.archive(first,"received.zip");
    require(inspect("received.zip",t.id).nodes==incoming.nodes,"跨端 ZIP 不一致");
    std::cout<<"OK C++ MiniZip to Go and back, UTF-8, empty entries, retry and conflict"<<std::endl;

    const Tree original=scan("local");
    Restore restore{"journal",t,[](Access access,Action action){action("local",access==Access::Inspect?0:128*MiB);}};
    require(restore.compare(first,"received.zip").find("不一致")!=string::npos &&
            scan("local").nodes==original.nodes && restore.pending().latest().is_null(),
            "只读比对改变了进度或报告不符");
    std::cout<<"OK read-only comparison of real HTTPS ZIP with independent local tree"<<std::endl;
    auto protect=[&](const string& op,const string& path){
        return api.upload(t,path,"导入前自动备份",op,true);
    };
    string ignoredOp;
    expectFailure([&]{
        restore.run(first,"received.zip",GiB,[&](const string& op,const string& path)->Json {
            ignoredOp=op;
            auto stored=protect(op,path);
            require(stored.at("version")==2,"保护副本未入库");
            throw std::runtime_error("模拟保护回执丢失");
        });
    },"模拟保护回执丢失");
    require(scan("local").nodes==original.nodes && restore.pending().latest().is_null(),
            "未确认保护副本时改变了原进度");
    Restore retry=restore;
    retry.run(first,"received.zip",GiB,[&](const string& op,const string& path) {
        require(op==ignoredOp,"保护重试更改了任务号");
        return protect(op,path);
    });
    std::cout<<"OK lost protection receipt retried with original operation and ZIP"<<std::endl;
    auto job=restore.last().latest();
    saves=api.request("GET",group);
    require(saves.size()==2 && saves.at(0).at("protected")==true &&
            job.at("point")==saves.at(0).at("id") && job.at("pointVersion")==2 &&
            scan("local").nodes==incoming.nodes,"服务器保护或隔离导入失败");
    api.archive(saves.at(0),"undo.zip");
    restore.run(saves.at(0),"undo.zip",GiB,protect);
    require(scan("local").nodes==original.nodes && restore.last().latest().at("pointVersion")==3,
            "隔离撤销失败");
    std::cout<<"OK protected version 2, restored prior version, undo with version 3"<<std::endl;

    auto games=api.request("GET","/games");
    require(games.size()==1,"未找到传输测试对象");
    auto game=games.at(0);
    auto plan=api.installIndex(game);
    require(plan.parts.size()==3 && plan.version==5,"安装内容索引不符");
    Count total=0;
    for(const auto& part:plan.parts){
        copyPart(part,[&](const ContentPart& c,Count pos,Count amount){
            return api.contentRange(plan,c,pos,amount);
        },[&](const ContentPart&,Count,const string& data){total+=data.size();});
    }
    require(total==plan.installedSize,"安装内容字节数不符");
    std::cout<<"OK TLS install index, per-content 206, byte count and SHA-256"<<std::endl;
    auto length=game.at("size").get<Count>();
    auto bytes=api.range(game,0,3000)+api.range(game,3000,length-3000);
    require(hash(bytes)==field(game,"sha256"),"范围传输摘要不符");
    std::cout<<"OK two HTTP range responses and SHA-256, synthetic transport only"<<std::endl;
    std::cout<<"CHECK_ADMIN"<<std::endl;
    string go;
    require(bool(std::cin>>go) && go=="continue","管理员测试中断");
    expectFailure([&]{api.range(game,0,1);},"权限");
    expectFailure([&]{api.contentRange(plan,plan.parts.front(),0,1);},"权限");
    auto external=api.request("GET",group).at(0);
    require(external.at("external")==true && external.at("version")==4,"外部存档未入库");
    api.archive(external,"normalized.zip");
    auto fromBrowser=inspect("normalized.zip",t.id);
    require(fromBrowser.nodes.at("slot/进度").sha==hash("browser") &&
            fromBrowser.nodes.at("empty").folder(),"外部归一化 ZIP 不一致");
    std::cout<<"OK unpublished object denied, normalized browser ZIP accepted"<<std::endl;
    std::cout<<"CHECK_SECOND_DEVICE"<<std::endl;
    Api peer{"127.0.0.1",port,pin,{}};
    require(bool(std::cin>>peer.token) && hexId(peer.token) && peer.token!=api.token,"第二设备凭据异常");
    auto b=t;
    b.user=hash("other-local-user");
    require(peer.request("GET","/profiles").empty() && peer.request("GET",group).empty(),
            "授权前 B 可见 A 的档案或存档");
    expectFailure([&]{peer.archive(external,"denied.zip");},"权限");
    expectFailure([&]{peer.request("PUT","/bindings",{{"userId",b.user},{"profileId",b.profile}});},"权限");
    require(!exists("denied.zip"),"未授权下载产生了本地文件");
    std::cout<<"CHECK_GRANT_B"<<std::endl;
    require(bool(std::cin>>go) && go=="continue","管理员授权中断");
    peer.request("PUT","/bindings",{{"userId",b.user},{"profileId",b.profile}});
    require(peer.request("GET",group).size()==4,"授权后 B 无法读取共享历史");
    peer.archive(external,"peer-v4.zip");
    require(fileHash("peer-v4.zip")==fileHash("normalized.zip"),"授权后 B 读取的 v4 不一致");
    std::cout<<"OK B denied list, archive and binding until explicit grant; shared v4 verified"<<std::endl;
    checkSameDevice(peer,api);

    // A 已选中 v4。B 在 A 本地副本完成后、服务器保护点生成前插入 v5。
    Json inserted;
    restore.run(external,"normalized.zip",GiB,[&](const string& op,const string& path){
        inserted=peer.upload(b,"first.zip","B 交错备份",operation(),false);
        auto point=protect(op,path);
        require(inserted.at("version")==5 && point.at("version")==6 &&
                inserted.at("deviceId")!=point.at("deviceId") && point.at("protected")==true,
                "交错提交的版本或来源错误");
        return point;
    });
    auto frozen=restore.last().latest();
    require(frozen.at("source")==external.at("id") && frozen.at("pointVersion")==6 &&
            scan("local").nodes==fromBrowser.nodes,"A 没有导入已选版本或记录实际保护点");
    std::cout<<"CHECK_PROTECTED_DELETE"<<std::endl;
    require(bool(std::cin>>go) && go=="continue","保护点删除检查中断");
    pack("local","manual.zip",fromBrowser,fromBrowser.manifest(t.id,t.version,"手动"));
    auto manual=api.upload(t,"manual.zip","后续手动备份",operation(),false);
    auto lookup=[](const Json& rows,const Json& id) -> Json {
        for (const auto& row:rows) if (row.at("id")==id) return row;
        throw std::runtime_error("版本标识已丢失");
    };
    auto point=lookup(api.request("GET",group),frozen.at("point"));
    require(manual.at("version")==7 && point.at("version")==6 && point.at("protected")==true &&
            point.at("archiveSha256")==frozen.at("zipHash"),"手动备份后原保护点错误");
    api.archive(point,"by-id.zip");
    restore.run(point,"by-id.zip",GiB,protect);
    auto undone=restore.last().latest();
    require(undone.at("source")==point.at("id") && undone.at("pointVersion")==8 &&
            scan("local").nodes==original.nodes,"交错提交后撤销未还原 A 的原始进度");
    std::cout<<"OK A chose v4, B added v5, v6 protected against delete twice, v7 manual, undo by v6 ID protected as v8"<<std::endl;
    std::cout<<"CHECK_REVOKE"<<std::endl;
    require(bool(std::cin>>go) && go=="continue","撤权测试中断");
    expectFailure([&]{api.request("GET",group);},"授权失效");
    expectFailure([&]{api.archive(point,"revoked.zip");},"授权失效");
    auto retained=peer.request("GET",group);
    require(retained.size()==8 && lookup(retained,inserted.at("id")).at("version")==5 &&
            lookup(retained,manual.at("id")).at("version")==7,"撤权后 B 的历史不完整");
    peer.archive(lookup(retained,frozen.at("point")),"retained.zip");
    require(inspect("retained.zip",t.id).nodes==original.nodes,"撤权 A 后 B 不能取回保护点");
    std::cout<<"OK A revoked while B retains all versions and downloads original progress"<<std::endl;
    std::cout<<"PASS device token revoked, original files preserved"<<std::endl;
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
