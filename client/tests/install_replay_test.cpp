#ifdef __SWITCH__
#error Desktop-only check. Do not include device services or an installation backend.
#endif
#include "../source/install_system.cpp"
#include <iostream>
using namespace sv;
namespace {
int assertions=0;
void ok(bool condition,const string& name) {
    if (!condition) throw std::runtime_error("Failed: "+name);
    std::cout<<"OK "<<++assertions<<" "<<name<<"\n";
}
template<class F> void denies(F action,const string& name) {
    try { action(); } catch (const std::exception&) { ok(true,name);return; }
    throw std::runtime_error("Unexpected acceptance: "+name);
}
}
int main() try {
    ContentPlan plan{};
    plan.title=0x0100123456789000ull;
    plan.gameId=hash("game").substr(0,32);
    plan.version=52;
    plan.size=20000;plan.installedSize=12000;
    plan.requiresRightsCheck=false;
    plan.sha=hash("package");
    plan.snapshot={{"sha256",plan.sha},{"requiresRightsCheck",false},{"chunkSize",4194304}};
    const string owner=hash("user"),device=hash("device").substr(0,32),pin=hash("certificate"),
                 token=hash("token"),task=hash("install").substr(0,32),download=hash("download").substr(0,32);
    Json saved={{"task",download},{"plan",plan.snapshot},{"titleId","0100123456789000"},{"verifiedLocal",true},
        {"installUser",owner},{"server",pin},{"device",token},{"installOperation",task},{"available",true}};
    Json rows=Json::array();
    for (uint8_t type:{0,1,3}) {
        auto digest=hash(to_string(type)),id=digest.substr(0,32);
        plan.parts.push_back({id,digest,4000,type});
        rows.push_back({{"content",id},{"temporary",hash("temp"+id).substr(0,32)},
            {"sealed",true},{"created",true},{"registered",false}});
    }
    auto make=[&]{return receipt(plan,saved,owner,device,pin,token,task);};
    auto expected=make(),state=expected;
    state["items"]=rows;
    state["phase"]="sealed";
    state["registrationStarted"]=false;
    ok(!checkReceipt(state,expected,plan),"only an unregistered state may enter empty-scene checks");
    auto mutate=[&](const string& why,const std::function<void(Json&)>& change) {
        Json copy=state;
        change(copy);
        denies([&]{checkReceipt(copy,expected,plan);},why);
    };
    for (auto i=expected.begin();i!=expected.end();++i) {
        string k=i.key();
        mutate("mismatch "+k,[&](Json& j){j[k]=nullptr;});
    }
    mutate("invalid version type",[](Json& j){j["version"]=52.0;});
    mutate("missing record",[](Json& j){j["items"].erase(1);});
    mutate("substituted content",[](Json& j){j["items"][0]["content"]=string(32,'a');});
    mutate("repeated temporary ID",[](Json& j){j["items"][2]["temporary"]=j["items"][0]["temporary"];});
    mutate("nonhex placeholder",[](Json& j){j["items"][2]["temporary"]=string(32,'x');});
    mutate("claimed creation without placeholder",[](Json& j){j["items"][1]["temporary"]=string(32,'0');});
    mutate("sealed without creation",[](Json& j){j["items"][0]["created"]=false;});
    mutate("non-sequential staging",[](Json& j){j["items"][0]["sealed"]=false;});
    mutate("ambiguous registration",[](Json& j){j["items"][1]["registered"]=true;});
    mutate("unknown phase",[](Json& j){j["phase"]="unknown";});
    mutate("missing start marker",[](Json& j){j.erase("registrationStarted");});
    state["registrationStarted"]=true;
    state["phase"]="pending";
    ok(checkReceipt(state,expected,plan),"possible registration always requires full system verification");
    mutate("registration hole",[](Json& j){j["items"][1]["registered"]=true;});
    mutate("uncommitted metadata",[](Json& j){j["phase"]="announcing";});
    for(auto& item:state["items"]) item["registered"]=true;
    state["phase"]="verifying";
    ok(checkReceipt(state,expected,plan),"fully registered record eligible for read-only check");
    for (const string k:{"verifiedLocal","available","installUser","server","device","task","installOperation","plan"}) {
        auto old=saved;
        saved[k]=false;
        denies(make,"altered persisted task "+k);
        saved=old;
    }
    auto altered=saved;
    altered["addedField"]="diff";
    auto alternative=receipt(plan,altered,owner,device,pin,token,task);
    denies([&]{checkReceipt(state,alternative,plan);},"job digest changed");
    plan.requiresRightsCheck=true;
    denies(make,"ticket-dependent plan");
    std::cout<<"PASS "<<assertions<<" isolated receipt checks. No device, network or installer.\n";
    return 0;
} catch (const std::exception& e) {std::cerr<<e.what()<<"\n";return 1;}
