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

int main() try {
    // This executable cannot be aimed at a remote host. Only the isolated
    // companion process passes the one-time code over stdin.
    int port,unused;
    string pin,code;
    require(bool(std::cin>>port>>pin>>code>>unused),"缺少隔离环境");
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
    auto device=api.request("POST","/devices/pair",pair);
    api.token=field(device,"token");
    expectFailure([&]{api.request("POST","/devices/pair",pair);},"失效");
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
    restore.run(first,"received.zip",GiB,protect);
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
    std::cout<<"CHECK_REVOKE"<<std::endl;
    require(bool(std::cin>>go) && go=="continue","撤权测试中断");
    expectFailure([&]{api.request("GET",group);},"授权失效");
    std::cout<<"PASS device token revoked, original files preserved"<<std::endl;
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<std::endl;
    return 1;
}
