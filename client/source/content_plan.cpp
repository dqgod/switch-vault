#include "content_plan.hpp"
namespace sv {
Bytes decodeHex(const string& value) {
    require(value.size() && (value.size()&1)==0 && hexId(value,value.size()),"内容标识格式错误");
    Bytes result;
    for(size_t n=0;n<value.size();n+=2)
        result.push_back(static_cast<uint8_t>(std::stoul(value.substr(n,2),nullptr,16)));
    return result;
}
namespace {
Count number(const Json& object,const char* key) {
    const auto& n=object.at(key);
    require(n.is_number_unsigned() || (n.is_number_integer() && n.get<int64_t>()>=0),
            "安装索引缺少有效的数值");
    return n.get<Count>();
}
Count le(const Bytes& b,size_t off,size_t n){
    require(n<=8 && off<=b.size() && n<=b.size()-off,"本体清单不完整");
    Count result=0;
    for(size_t i=0;i<n;i++) result|=Count(b[off+i])<<(i*8);
    return result;
}
void pushLE(Bytes& out,Count value,int bytes) {
    for(int i=0;i<bytes;i++,value>>=8) out.push_back(static_cast<uint8_t>(value));
}
}
ContentPlan ContentPlan::parse(const Json& idx,const Json& game) {
    ContentPlan p{};
    p.snapshot=idx;
    p.requiresRightsCheck=idx.value("requiresRightsCheck",true);
    p.gameId=field(idx,"gameId");
    p.sha=field(idx,"sha256");
    const auto titleId=field(idx,"titleId");
    const auto expected=number(idx,"contentVersion");
    p.size=number(idx,"size");p.installedSize=number(idx,"installedSize");
    require(game.at("published")==true && game.at("verified")==true && hexId(p.gameId,32) &&
            p.gameId==field(game,"id") && p.size==number(game,"size") && p.size>0 &&
            p.size<=1024*GiB && hexId(p.sha) && p.sha==field(game,"sha256") &&
            hexId(titleId,16) && titleId==field(game,"titleId") && expected<=UINT32_MAX &&
            expected==number(game,"contentVersion") && number(idx,"chunkSize")==Segments::requestSize,
            "已上架的游戏发生变化，请重新载入");
    p.title=std::stoull(titleId,nullptr,16);
    p.version=uint32_t(expected);
    require((p.title>>48)==0x0100 && p.title>=0x0100000000010000ULL && (p.title&0xfff)==0,
            "仅接受普通用户游戏本体");
    const auto& rows=idx.at("contents");
    require(rows.is_array() && rows.size()>=3 && rows.size()<=512,"游戏内容数量不符");
    static const std::map<string,uint8_t> types={{"Meta",0},{"Program",1},{"Data",2},
        {"Control",3},{"HtmlDocument",4},{"Manual",4},{"LegalInformation",5}};
    std::set<string> ids;
    int counts[6]={};
    Count total=0;
    for(const auto& row:rows){
        auto t=types.find(field(row,"type"));
        require(t!=types.end(),"本体包含不支持的类型");
        ContentPart part{field(row,"contentId"),field(row,"sha256"),number(row,"size"),t->second};
        require(hexId(part.id,32) && hexId(part.sha) && part.sha==lower(part.sha) &&
                part.sha.substr(0,32)==part.id && ids.insert(part.id).second,
                "重复内容或内容编号与 SHA-256 不匹配");
        require(part.size>=0xc00 && part.size<=128*GiB-total &&
                (part.type!=0 || part.size<=16*MiB),"内容大小不正确");
        counts[part.type]++;
        total+=part.size;
        p.parts.push_back(part);
    }
    require(total==p.installedSize && p.parts.front().type==0 && counts[0]==1 &&
            counts[1]>=1 && counts[3]>=1,"本体内容不完整或总大小错误");
    return p;
}

// 只接受系统从原始 Meta NCA 挂载出来的二进制 Application CNMT。
// 拒绝附加依赖、补丁和需要其他应用版本的变种。保留原系统版本要求。
Bytes ContentPlan::databaseEntry(const Bytes& b,uint32_t firmware) const {
    require(b.size()>=80 && b.size()<=1024*1024,"系统清单长度错误");
    auto count=le(b,16,2);
    require(le(b,0,8)==title && le(b,8,4)==version && b[12]==0x80 && b[13]==0 &&
            le(b,14,2)==16 && count+1==parts.size() && le(b,18,2)==0 &&
            b[20]==0 && b[21]==0 && b[22]==0 && b[23]<=1 && le(b,28,4)==0 &&
            b.size()==48+count*56+32 && le(b,32,8)==title+0x800,
            "系统清单与所选本体、版本或内容数量不符");
    require(firmware && le(b,24,4)<=firmware && le(b,40,4)<=firmware && le(b,44,4)==0,
            "系统版本或依赖条件不满足，已停止安装");
    require(digest(b.data(),b.size()-32)==hex(b.data()+b.size()-32,32),"二进制清单摘要不符");
    std::map<string,const ContentPart*> remaining;
    for(size_t i=1;i<parts.size();i++) remaining.emplace(parts[i].id,&parts[i]);
    Bytes db;
    pushLE(db,16,2);pushLE(db,parts.size(),2);pushLE(db,0,2);
    db.push_back(b[20]);db.push_back(b[13]);
    db.insert(db.end(),b.begin()+32,b.begin()+48);
    auto meta=decodeHex(parts.front().id);
    db.insert(db.end(),meta.begin(),meta.end());
    pushLE(db,parts.front().size,5);pushLE(db,0,3);
    bool mainProgram=false,control=false;
    std::set<uint16_t> offsets;
    for(size_t n=0;n<count;n++) {
        size_t at=48+n*56;
        auto item=remaining.find(hex(b.data()+at+32,16));
        require(item!=remaining.end() && hex(b.data()+at,32)==item->second->sha &&
                le(b,at+48,5)==item->second->size && b[at+54]==item->second->type,
                "系统清单与服务器内容不一致");
        require((b[at+53]&0xf0)==0,"未知内容属性");
        if (b[at+54]==1 || b[at+54]==3)
            require(offsets.insert(uint16_t(b[at+54])*256+b[at+55]).second,"重复的程序或控制索引");
        mainProgram|=(b[at+54]==1 && b[at+55]==0);
        control|=(b[at+54]==3 && b[at+55]==0);
        db.insert(db.end(),b.begin()+at+32,b.begin()+at+56);
        remaining.erase(item);
    }
    require(mainProgram && control && remaining.empty(),"缺少主程序或控制记录");
    return db;
}
string ContentPlan::directory(const string& home) const {
    require(hexId(sha),"缓存标识无效");
    return home+"/stage-"+sha;
}
Segments ContentPlan::segments(const string& home,const ContentPart& part) const{
    return {directory(home),part.size,part.sha};
}
Count ContentPlan::cached(const string& home) const{
    Count n=0;
    if(exists(directory(home))) for(const auto& part:parts) n+=segments(home,part).offset();
    return n;
}
void ContentPlan::discard(const string& home) const{
    if(!exists(directory(home)))return;
    for(const auto& part:parts) segments(home,part).cancel();
    if(list(directory(home)).empty())erase(directory(home),true);
}
void ContentPlan::copyCached(const string& home,const ContentPart& item,const SavePart& write) const {
    auto local=segments(home,item);
    require(local.offset()==item.size,"缓存长度变化，停止安装");
    std::unique_ptr<File> file;
    copyPart(item,[&](const ContentPart&,Count from,Count length){
        if(!file || from%Segments::partSize==0)
            file=std::make_unique<File>(local.part(from/Segments::partSize),"rb");
        string buffer(length,'\0');
        require(file->read(buffer.data(),length)==length,"缓存读取不完整");
        return buffer;
    },write);
}
void copyPart(const ContentPart& item,const ReadPart& fetch,const SavePart& write) {
    Sha sha;
    for(Count pos=0;pos<item.size;){
        Count n=std::min(Segments::requestSize,item.size-pos);
        string data=fetch(item,pos,n);
        require(data.size()==n,"内容分块长度错误");
        sha.update(data.data(),data.size());
        write(item,pos,data);pos+=n;
    }
    require(sha.finish()==item.sha,"安装内容 SHA-256 不符，已阻止提交");
}
}
