#include "content_plan.hpp"
#include "install_transaction.hpp"
#include <filesystem>
#include <iostream>
namespace fs=std::filesystem;
using namespace sv;
namespace {
// Synthetic, non-executable records only. No keys, tickets, games, device I/O or live database.
constexpr Count title=0x0100123456789000ULL;
constexpr uint32_t version=0x02010406U,firmware=0x12345678U;
int passed=0;
void ok(bool good,const string& label) {
    if (!good) throw std::runtime_error("FAIL "+label);
    std::cout<<"OK "<<++passed<<" "<<label<<"\n";
}
template<class F>
void reject(F f,const string& label) {
    try { f(); } catch (const std::exception&) {ok(true,label);return;}
    throw std::runtime_error("unexpected acceptance: "+label);
}
void le(Bytes& b,size_t pos,Count value,size_t n) {
    for (size_t j=0;j<n;j++) b.at(pos+j)=uint8_t(value>>(8*j));
}
void addBinary(Bytes& b,size_t pos,const string& value) {
    auto digit=[](char c){return c<='9'?c-'0':c-'a'+10;};
    for (size_t j=0;j<value.size()/2;j++) b.at(pos+j)=uint8_t(16*digit(value[2*j])+digit(value[2*j+1]));
}
void seal(Bytes& b) {
    addBinary(b,b.size()-32,digest(b.data(),b.size()-32));
}
Json row(const string& type,const string& sha,Count size) {
    return {{"contentId",sha.substr(0,32)},{"sha256",sha},{"type",type},{"size",size}};
}
struct Fixture {
    Json game,index;
    Fixture() {
        game={{"id",hash("entry").substr(0,32)},{"sha256",hash("archive")},{"titleId","0100123456789000"},
              {"contentVersion",version},{"size",Count(512*MiB)},{"verified",true},{"published",true}};
        index={{"gameId",game.at("id")},{"sha256",game.at("sha256")},{"titleId",game.at("titleId")},
               {"contentVersion",version},{"size",game.at("size")},{"chunkSize",Segments::requestSize},
               {"contents",Json::array()},{"installedSize",Count(0)}};
        add("Meta",hash(string(0xc00,'m')),0xc00);
        add("Program",hash(string(0x2200,'p')),0x2200);
        add("Control",hash(string(0x3700,'c')),0x3700);
    }
    void add(const string& type,const string& sha,Count n) {
        index["contents"].push_back(row(type,sha,n));
        index["installedSize"]=index.at("installedSize").get<Count>()+n;
    }
    ContentPlan parse() const {return ContentPlan::parse(index,game);}
};
Bytes record(const ContentPart& p) {
    Bytes out(24);
    addBinary(out,0,p.id);
    le(out,16,p.size,5);
    out[22]=p.type;
    return out;
}
Bytes metadata(const ContentPlan& p) {
    size_t n=p.parts.size()-1;
    Bytes body(48+56*n+32);
    le(body,0,title,8);
    le(body,8,version,4);
    body[12]=0x80;
    le(body,14,16,2);
    le(body,16,n,2);
    le(body,24,firmware-1,4);
    le(body,32,title+0x800,8);
    le(body,40,firmware,4);
    for (size_t j=0;j<n;j++) {
        size_t pos=48+56*j;
        const auto& part=p.parts.at(j+1);
        addBinary(body,pos,part.sha);
        auto info=record(part);
        std::copy(info.begin(),info.end(),body.begin()+pos+32);
    }
    seal(body);
    return body;
}
Bytes expected(const ContentPlan& p) {
    // Independently construct the target 8-byte DB header, 16-byte application
    // extension, and 24-byte records including the metadata record itself.
    Bytes result(24);
    result[0]=16;
    le(result,2,p.parts.size(),2);
    le(result,8,title+0x800,8);
    le(result,16,firmware,4);
    for (const auto& item:p.parts) {
        auto buf=record(item);
        result.insert(result.end(),buf.begin(),buf.end());
    }
    return result;
}
void indexes() {
    auto f=Fixture{};
    auto plan=f.parse();
    ok(plan.title==title && plan.version==version && plan.parts.size()==3 &&
       plan.parts[0].type==0 && plan.parts[1].type==1 && plan.parts[2].type==3 &&
       plan.snapshot==f.index && plan.installedSize==0xc00+0x2200+0x3700,"canonical immutable identity");
    ok(plan.requiresRightsCheck,"absent authorization hint defaults to rights check");
    f.index["requiresRightsCheck"]=true;
    ok(f.parse().requiresRightsCheck,"rights-dependent package keeps mandatory check");
    f.index["requiresRightsCheck"]=false;
    ok(!f.parse().requiresRightsCheck,"no-ticket hint preserved separately from system authorization");
    f.index["requiresRightsCheck"]="false";
    reject([&]{f.parse();},"type confusion in rights flag");
    for (const string key:{"published","verified"}) {
        Fixture changed;
        changed.game[key]=false;
        reject([&]{changed.parse();},"game "+key+" invalid");
    }
    for (const string key:{"gameId","sha256","titleId","size","contentVersion","chunkSize","installedSize"}) {
        Fixture changed;
        changed.index[key]=key=="titleId"?Json("010012345678A000"):
            key=="sha256"?Json(hash("different")):key=="gameId"?Json(hash("other").substr(0,32)):Json(7);
        reject([&]{changed.parse();},"index mismatch "+key);
    }
    for (const string bad:{"010000000000F000","0100123456789800","0000000000000000","01001234567890X0"}) {
        Fixture changed;
        changed.index["titleId"]=bad;
        changed.game["titleId"]=bad;
        reject([&]{changed.parse();},"invalid application ID "+bad);
    }
    for (const auto& bad:std::vector<Json>{Json(-1),Json(3.5),Json(0x100000000ULL),Json("0")}) {
        Fixture changed;
        changed.index["contentVersion"]=bad;changed.game["contentVersion"]=bad;
        reject([&]{changed.parse();},"invalid version "+bad.dump());
    }
    auto malformed=[](const string& why,const std::function<void(Json&)>& change) {
        Fixture f;
        auto& rows=f.index["contents"];
        change(rows);
        Count total=0;
        for (const auto& item:rows) total+=item.at("size").get<Count>();
        f.index["installedSize"]=total;
        reject([&]{f.parse();},why);
    };
    malformed("non-Meta first",[](Json& c){std::swap(c[0],c[1]);});
    malformed("unlisted type",[](Json& c){c[1]["type"]="Unsupported";});
    malformed("duplicate content",[](Json& c){auto copy=c[1];c.push_back(copy);});
    malformed("duplicate metadata",[](Json& c){c.push_back(row("Meta",hash("extra"),0xc00));});
    malformed("oversized Meta",[](Json& c){c[0]["size"]=16*MiB+1;});
    malformed("undersized program",[](Json& c){c[1]["size"]=0xbff;});
    malformed("expanded total limit",[](Json& c){c[1]["size"]=128*GiB;});
    malformed("content hash prefix",[](Json& c){c[1]["contentId"]=string(32,'0');});
    malformed("invalid SHA-256",[](Json& c){c[1]["sha256"]=string(64,'z');});
    malformed("missing control",[](Json& c){c[2]["type"]="Data";});
    malformed("missing program",[](Json& c){c[1]["type"]="Data";});
    malformed("excess entries",[](Json& c){while (c.size()<513)c.push_back(row("Data",hash(to_string(c.size())),0xc00));});
    reject([]{decodeHex("abc");},"odd hexadecimal");
    reject([]{decodeHex("x0");},"nonhexadecimal");
}
void cnmt() {
    auto plan=Fixture{}.parse();
    auto raw=metadata(plan),original=raw;
    auto db=plan.databaseEntry(raw,firmware);
    ok(db==expected(plan) && db.size()==96 && raw==original,"byte-for-byte database projection without input mutation");
    auto change=[&](size_t at,Count value,int n,const string& label) {
        Bytes b=original;
        le(b,at,value,n);seal(b);
        reject([&]{plan.databaseEntry(b,firmware);},label);
    };
    change(0,title+0x1000,8,"different title");
    change(8,version+1,4,"different version");
    change(12,0x81,1,"patch not application");
    change(13,1,1,"incompatible platform");
    change(14,15,2,"invalid extension length");
    change(16,3,2,"content count mismatch");
    change(18,1,2,"unexpected dependency count");
    change(20,0x80,1,"unknown application attributes");
    change(21,3,1,"preset storage target");
    change(22,1,1,"partial content install");
    change(23,2,1,"invalid committed flag");
    change(24,firmware+1,4,"download requires newer system");
    change(28,1,4,"reserved bits");
    change(32,title+0x900,8,"wrong patch id");
    change(40,firmware+1,4,"application requires newer system");
    change(44,1,4,"requires additional application version");
    change(48,original[48]^1,1,"body hash changed after valid CNMT seal");
    change(48+32,original[48+32]^1,1,"body content id mismatch");
    change(48+48,0x2201,5,"content length mismatch");
    change(48+53,0x10,1,"unknown content attributes");
    change(48+54,3,1,"content type mismatch");
    change(48+55,1,1,"missing main program");
    change(48+56+55,1,1,"missing main control record");
    reject([&]{plan.databaseEntry(raw,0);},"unknown system version");
    reject([&]{plan.databaseEntry(raw,firmware-1);},"installed system too old");
    raw.back()^=1;
    reject([&]{plan.databaseEntry(raw,firmware);},"wrong CNMT digest");
    raw=original;raw.pop_back();
    reject([&]{plan.databaseEntry(raw,firmware);},"truncated CNMT");
    raw=original;raw.push_back(0);
    reject([&]{plan.databaseEntry(raw,firmware);},"trailing CNMT bytes");
    reject([&]{plan.databaseEntry(Bytes(1024*1024+1),firmware);},"malformed oversized binary manifest");
    raw=original;
    std::copy_n(raw.begin()+48,56,raw.begin()+104);
    seal(raw);
    reject([&]{plan.databaseEntry(raw,firmware);},"CNMT duplicate record");
    for (const string type:{"Program","Control"}) {
        Fixture f;
        f.add(type,hash("alternate"),0xcc0);
        auto multi=f.parse();
        auto source=metadata(multi);
        reject([&]{multi.databaseEntry(source,firmware);},"duplicate "+type+" id offset");
        source.at(48+2*56+55)=1;
        seal(source);
        auto result=multi.databaseEntry(source,firmware);
        ok(result.back()==1 && result.size()==120,"distinct "+type+" id offset preserved");
    }
    Fixture high;
    high.add("Data",hash("logical size test"),4*GiB+12345);
    auto big=high.parse();
    ok(big.databaseEntry(metadata(big),firmware)==expected(big),"five-byte size above 4 GiB preserved");
}
void callbacks() {
    string payload(4096,'f');
    auto checksum=hash(payload);
    ContentPart item{checksum.substr(0,32),checksum,payload.size(),1};
    Count delivered=0;
    auto sink=[&](const ContentPart&,Count offset,const string& data){
        require(offset==delivered,"writer offset");
        delivered+=data.size();
    };
    for (auto n:{4095,4097}) {
        reject([&]{copyPart(item,[&](const auto&,Count,Count){return string(n,'f');},sink);},"incorrect source length "+to_string(n));
        ok(!delivered,"bad length never sent to writer");
    }
    // copyPart allows temporary staging only. An invalid final hash must throw before the caller commits.
    bool committed=false;
    reject([&]{
        copyPart(item,[&](const auto&,Count,Count){return string(4096,'x');},sink);
        committed=true;
    },"bad staged digest prevents return");
    ok(!committed,"no successful commit on integrity error");
    reject([&]{copyPart(item,[&](const auto&,Count,Count){return payload;},
        [](const auto&,Count,const string&){throw std::runtime_error("write denied");});},"storage callback failure propagates");
}
void cached() {
    const string home=".";
    require(list(home).empty(),"run this fixture only in a fresh empty directory");
    const auto marker=home+"/unrelated.bin";
    {File f(marker,"wb");f.write("keep",4);}
    const Count block=Segments::requestSize,split=Segments::partSize;
    require(split%block==0,"segment alignment");
    const string body(block,'\0'),tail(0x1801,'s');
    Sha source;
    for (Count pos=0;pos<split;pos+=block) source.update(body.data(),body.size());
    source.update(tail.data(),tail.size());
    Fixture fixture;
    fixture.add("Data",source.finish(),split+tail.size());
    auto plan=fixture.parse();
    auto item=plan.parts.back();
    auto files=plan.segments(home,item);
    ok(plan.cached(home)==0,"new task has no staged bytes");
    auto directory=plan.directory(home);
    dir(directory);
    {File f(files.part(0),"wb");f.close();}
    fs::resize_file(files.part(0),split);
    ok(plan.cached(home)==split,"resume exact segment boundary");
    auto discard=[](const auto&,Count,const string&){};
    reject([&]{plan.copyCached(home,item,discard);},"missing final segment");
    files.append(split,tail);
    auto before0=fileHash(files.part(0)),before1=fileHash(files.part(1));
    Count calls=0,copied=0;
    plan.copyCached(home,item,[&](const auto& current,Count offset,const string& data){
        require(current.id==item.id && offset==copied && data==(offset==split?tail:body),"wrong cross-segment data");
        ++calls;copied+=data.size();
    });
    ok(calls==split/block+1 && copied==item.size && plan.cached(home)==item.size,
       "re-hash 256 MiB boundary and unaligned tail in bounded 4 MiB reads");
    ok(fileHash(files.part(0))==before0 && fileHash(files.part(1))==before1,"successful reads preserve cache");
    reject([&]{plan.copyCached(home,item,[](const auto&,Count,const string&){throw std::runtime_error("cancel");});},
           "stop when temporary destination rejects write");
    ok(fileHash(files.part(0))==before0 && fileHash(files.part(1))==before1,"failed copy preserves cache");
    {File f(files.part(1),"wb");auto damaged=tail;damaged.back()^=1;f.write(damaged.data(),damaged.size());}
    auto bad=fileHash(files.part(1));
    reject([&]{plan.copyCached(home,item,discard);},"same-length corruption in final segment");
    ok(fileHash(files.part(1))==bad && fileHash(files.part(0))==before0,"mismatch leaves original segments unchanged");
    {File f(files.part(1),"ab");f.write("x",1);}
    reject([&]{plan.copyCached(home,item,discard);},"oversize final segment");
    {File f(directory+"/other.dat","wb");f.write("keep",4);}
    plan.discard(home);
    ok(!exists(files.part(0)) && !exists(files.part(1)) && fileHash(directory+"/other.dat")==hash("keep") &&
       fileHash(marker)==hash("keep"),"task cleanup isolated from unrelated data");
    plan.sha="../unsafe";
    reject([&]{plan.discard(home);},"reject path-like archive identity");
}
// This backend has no access to libnx. The vectors below are the entire simulated
// temporary storage and content index. Published entries are never rolled back
// as if they were disposable portions of an unrelated temporary transfer.
struct Backend final : InstallBackend {
    const ContentPlan& plan;
    Bytes binary,db;
    std::vector<string> events,staged,published;
    std::vector<Count> budgets;
    std::vector<string> phases;
    string failAt;
    int sourceChecks=0,rollbacks=0;
    uint32_t firstVersion=firmware,nextVersion=firmware;
    bool clear=true,announced=false;
    explicit Backend(const ContentPlan& p):plan(p),binary(metadata(p)),staged(p.parts.size()) {}
    void event(const string& name) {
        events.push_back(name);
        if (failAt==name) throw std::runtime_error("injected "+name);
    }
    void guard() {event("authorize"+to_string(++sourceChecks));}
    void progress(const string& phase,Count offset,Count total) {
        require(total==plan.installedSize && offset<=total,"invalid progress");
        if (phases.empty() || phases.back()!=phase) phases.push_back(phase);
        if (failAt=="checkpoint" && phase=="注册本体内容" && offset>0)
            throw std::runtime_error("journal write stopped");
    }
    uint32_t preflight(Count needed) override {
        budgets.push_back(needed);
        event("preflight"+to_string(budgets.size()));
        return budgets.size()==1?firstVersion:nextVersion;
    }
    void begin(size_t i) override {
        require(staged.at(i).empty() && published.empty(),"overwrite");
        event("begin"+to_string(i));
    }
    void append(size_t i,Count offset,const string& data) override {
        auto& buffer=staged.at(i);
        require(offset==buffer.size() && data.size()<=Segments::requestSize,"invalid write");
        buffer+=data;
        event("append"+to_string(i));
    }
    void seal(size_t i) override {
        require(hash(staged.at(i))==plan.parts.at(i).sha,"backend digest mismatch");
        event("seal"+to_string(i));
    }
    Bytes systemMetadata() override {event("metadata");return binary;}
    void publish(size_t i) override {
        require(sourceChecks==2 && budgets.size()==2,"publish before revalidation");
        published.push_back(std::move(staged.at(i)));
        event("publish"+to_string(i));
    }
    void commitMeta(const Bytes& record) override {
        require(published.size()==plan.parts.size(),"record committed before storage");
        db=record;event("commitMeta");
    }
    void announce() override {
        require(db==expected(plan),"wrong metadata entry");
        event("announce");announced=true;
    }
    bool rollbackTemporary() noexcept override {
        ++rollbacks;
        if (clear) staged.clear();
        return clear;
    }
};
void transactions() {
    const string home="t";
    dir(home);
    Fixture f;
    f.index["requiresRightsCheck"]=false;
    const auto plan=f.parse();
    dir(plan.directory(home));
    auto source=[&](size_t i) {
        const auto& part=plan.parts.at(i);
        return plan.segments(home,part).part(0);
    };
    auto fill=[&](size_t i,char value) {
        File file(source(i),"wb");
        string bytes(plan.parts[i].size,value);
        file.write(bytes.data(),bytes.size());
        file.close();
    };
    const auto run=[&](Backend& backend){
        InstallTransaction tx{backend.plan,home};
        tx.run(backend,[&]{backend.guard();},[&](const string& phase,Count pos,Count total){
            backend.progress(phase,pos,total);
        });
    };
    const auto fail=[&](Backend& backend,bool pending,const string& label) {
        string message;
        try {run(backend);} catch (const std::exception& e) {message=e.what();}
        ok(!message.empty() && (message.find("待核实")!=string::npos)==pending && !backend.announced,label);
    };
    {
        Backend a(plan);
        fail(a,false,"incomplete staged cache is rejected");
        ok(a.events.empty() && !a.rollbacks,"no backend touched for missing cache");
    }
    fill(0,'m');fill(1,'p');fill(2,'c');
    {
        auto rights=plan;rights.requiresRightsCheck=true;
        Backend a(rights);
        fail(a,false,"ticket requirement blocks entry");
        ok(a.events.empty() && a.phases.empty() && !a.rollbacks,"unverified ticket cannot stage, publish or announce");
    }
    {
        fill(2,'!');
        Backend a(plan);
        fail(a,false,"same-size corrupt cache detected before staging");
        ok(a.events.empty() && !a.rollbacks,"no backend side effects before complete digest verification");
        fill(2,'c');
    }
    for (auto name:{"authorize1","preflight1"}) {
        Backend a(plan); a.failAt=name;
        fail(a,false,string("guard refusal ")+name);
        ok(!a.rollbacks && a.published.empty() && a.db.empty() &&
           std::find(a.events.begin(),a.events.end(),"begin0")==a.events.end(),"guard refusal performs no write");
    }
    {
        Backend a(plan);a.firstVersion=0;
        fail(a,false,"unknown system version blocks the first write");
        ok(a.events==std::vector<string>{"authorize1","preflight1"},"only read-only checks on version failure");
    }
    for (auto name:{"begin0","append1","seal2","metadata","authorize2","preflight2"}) {
        Backend a(plan);a.failAt=name;
        fail(a,false,string("precommit exception ")+name);
        ok(a.rollbacks==1 && a.staged.empty() && a.published.empty() && a.db.empty(),
           string("only temporary state cleared after ")+name);
    }
    {
        Backend a(plan);a.binary.back()^=1;
        fail(a,false,"system content metadata hash invalid");
        ok(a.rollbacks==1 && a.events.back()=="metadata" && a.published.empty() && a.db.empty(),
           "invalid metadata rejected before any program content is staged");
    }
    {
        Backend a(plan);a.nextVersion=firmware+1;
        fail(a,false,"changed second system check fails closed");
        ok(a.sourceChecks==2 && a.rollbacks==1 && a.published.empty(),"no commit on changed preflight");
    }
    {
        Backend a(plan);a.failAt="append1";a.clear=false;
        fail(a,true,"unconfirmed temporary cleanup requires manual inspection");
        ok(a.rollbacks==1 && !a.staged.empty() && a.published.empty(),"preserve evidence on failed rollback");
    }
    for (auto name:{"publish0","publish1","checkpoint","commitMeta","announce"}) {
        Backend a(plan);a.failAt=name;
        fail(a,true,string("registration interruption is pending ")+name);
        ok(a.rollbacks==1 && !a.published.empty() && a.staged.empty(),
           "published record is not silently treated as removed");
    }
    {
        Backend a(plan);
        run(a);
        const std::vector<string> events{
            "authorize1","preflight1","begin0","append0","seal0","metadata","begin1","append1","seal1",
            "begin2","append2","seal2","authorize2","preflight2","publish0","publish1","publish2",
            "commitMeta","announce"};
        ok(a.events==events && a.announced && !a.rollbacks,"ordered guards, staging, registration, metadata and announcement");
        ok(a.budgets==std::vector<Count>{plan.installedSize+256*MiB,256*MiB},"peak and remaining capacity checks");
        ok(a.published.size()==plan.parts.size() && a.db==expected(plan),"captured content and exact projected DB record");
        ok(a.phases.front()=="校验暂存内容" && a.phases.back()=="登记本机应用","progress reflects actual transaction phases");
    }
    bool unchanged=plan.cached(home)==plan.installedSize;
    for (size_t i=0;i<plan.parts.size();i++) unchanged&=fileHash(source(i))==plan.parts[i].sha;
    ok(unchanged,"all transaction outcomes leave the verified source cache unchanged");
}
}
int main() try {
    indexes();cnmt();callbacks();cached();transactions();
    std::cout<<"PASS "<<passed<<" content plan tests with synthetic data\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr<<e.what()<<"\n";
    return 1;
}
