#include "api.hpp"
#include <mbedtls/ssl.h>
#include <mbedtls/net_sockets.h>
#include <sstream>
#include <cerrno>
#ifdef __SWITCH__
#include <switch.h>
#endif
#if defined(__SWITCH__) || defined(__linux__)
#include <sys/socket.h>
#include <arpa/inet.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#else
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#endif

namespace sv {
static bool parseServerAddress(const string& host,in_addr& address) {
    if (host.empty() || host.size()>15 || host.find_first_not_of("0123456789.")!=string::npos ||
        inet_pton(AF_INET,host.c_str(),&address)!=1) return false;
    // 不限制家庭网络的子网，保留合法的自定义路由。排除未指定、组播和保留地址。
    const auto first=ntohl(address.s_addr)>>24;
#ifdef __SWITCH__
    if (first==127) return false;
#elif defined(__linux__)
    // Linux 仅构建隔离传输测试，绝不使用外部服务器。
    if (ntohl(address.s_addr)!=0x7f000001) return false;
#endif
    return first>0 && first<224;
}
bool validServerAddress(const string& host) {
    in_addr address{};
    return parseServerAddress(host,address);
}
namespace {
static int randomBytes(void*,unsigned char* b,size_t n) {
#ifdef __SWITCH__
    randomGet(b,n);
    return 0;
#elif defined(__linux__)
    while (n) {
        const size_t amount=std::min<size_t>(n,256);
        if (getentropy(b,amount)) return -1;
        b+=amount;
        n-=amount;
    }
    return 0;
#else
    return BCryptGenRandom(nullptr,b,(ULONG)n,BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#endif
}
struct Connection {
    mbedtls_net_context net;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config cfg;
    string fingerprint;
    Connection() {
        mbedtls_net_init(&net);
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&cfg);
    }
    ~Connection() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&cfg);
        mbedtls_net_free(&net);
    }
    void start(const Api& api) {
        sockaddr_in addr{};
        addr.sin_family=AF_INET;
        require(api.port>0 && api.port<=65535 && parseServerAddress(api.host,addr.sin_addr),
                "请在设置中填写有效的服务器 IPv4 地址和端口");
        addr.sin_port=htons(static_cast<uint16_t>(api.port));
#if defined(__SWITCH__) || defined(__linux__)
        int fd=net.fd=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        require(fd>=0 && mbedtls_net_set_nonblock(&net)==0,"网络初始化失败");
        if (::connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof addr)!=0) {
            require(errno==EINPROGRESS || errno==EWOULDBLOCK,"网络不可达，请检查 Wi-Fi");
            struct pollfd event{fd,POLLOUT,0};
            require(::poll(&event,1,5000)>0,"服务器连接超时");
            int error=0;
            socklen_t len=sizeof error;
            require(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&len)==0 && error==0,"无法连接，请检查服务端口");
        }
        struct timeval t{15,0};
        require(mbedtls_net_set_block(&net)==0 &&
                setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&t,sizeof t)==0,"网络超时设置失败");
#else
        require(mbedtls_net_connect(&net,api.host.c_str(),to_string(api.port).c_str(),MBEDTLS_NET_PROTO_TCP)==0,
                "无法连接服务器");
#endif
        require(!mbedtls_ssl_config_defaults(&cfg,MBEDTLS_SSL_IS_CLIENT,MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT),
                "TLS 配置失败");
        mbedtls_ssl_conf_min_version(&cfg,MBEDTLS_SSL_MAJOR_VERSION_3,MBEDTLS_SSL_MINOR_VERSION_3);
        // 家庭服务器使用自签证书，认证依据是用户核对过的完整 DER 指纹。
        mbedtls_ssl_conf_authmode(&cfg,MBEDTLS_SSL_VERIFY_OPTIONAL);
        mbedtls_ssl_conf_rng(&cfg,randomBytes,nullptr);
        mbedtls_ssl_conf_read_timeout(&cfg,20000);
        require(!mbedtls_ssl_setup(&ssl,&cfg),"TLS 初始化失败");
        mbedtls_ssl_set_bio(&ssl,&net,mbedtls_net_send,mbedtls_net_recv,mbedtls_net_recv_timeout);
        int rc;
        do { rc=mbedtls_ssl_handshake(&ssl); }
        while (rc==MBEDTLS_ERR_SSL_WANT_READ || rc==MBEDTLS_ERR_SSL_WANT_WRITE);
        require(rc==0,"TLS 握手失败，请检查 HTTPS 端口与证书");
        auto cert=mbedtls_ssl_get_peer_cert(&ssl);
        require(cert && cert->raw.len,"服务器没有证书");
        fingerprint=digest(cert->raw.p,cert->raw.len);
        require(api.pin.empty() || api.pin==fingerprint,"证书指纹已变化，已暂停发送凭据。请核对网页指纹后重新配对");
    }
    void send(const void* data,size_t n) {
        const auto* p=static_cast<const unsigned char*>(data);
        while (n) {
            int sent=mbedtls_ssl_write(&ssl,p,std::min(n,size_t(16384)));
            require(sent>0,"发送中断，请检查网络并重试");
            p+=sent; n-=sent;
        }
    }
    void send(const string& value) { send(value.data(),value.size()); }
};
struct Request {
    string method,route;
    string mime="application/json",prefix,suffix,upload,headers,output;
    Count maxBytes=8*MiB;
    Request(string m,string p):method(std::move(m)),route(std::move(p)) {}
};
struct Reply {
    int status=0;
    std::map<string,string> fields;
    string body,pin;
    Json json() const {
        if (body.empty()) return nullptr;
        return Json::parse(body,[](int depth,Json::parse_event_t,Json&){
            require(depth<20,"服务器响应层次过深"); return true;
        });
    }
};
void parseHeaders(Reply& r,const string& headers) {
    std::istringstream input(headers);
    string line,protocol;
    std::getline(input,line);
    std::istringstream first(line);
    first>>protocol>>r.status;
    require((protocol=="HTTP/1.0" || protocol=="HTTP/1.1") && r.status>=100 && r.status<=599,
            "响应协议不支持");
    while (std::getline(input,line)) {
        if (!line.empty() && line.back()=='\r') line.pop_back();
        size_t split=line.find(':');
        require(split!=string::npos,"响应头错误");
        string name=lower(line.substr(0,split));
        if (name=="content-length" || name=="etag" || name=="content-range")
            require(!r.fields.count(name),"响应头重复");
        size_t start=line.find_first_not_of(" \t",split+1);
        r.fields[name]=start==string::npos?"":line.substr(start);
    }
    require(!r.fields.count("transfer-encoding"),"服务器返回不支持的传输格式");
}
Reply perform(const Api& api,const Request& q) {
    bool probe=q.route=="/api/v1/health" && q.method=="GET";
    bool pair=q.route=="/api/v1/devices/pair";
    require(probe || hexId(api.pin),"请先测试连接，再核对证书指纹");
    require(q.route.rfind("/api/v1/",0)==0 && q.route.find_first_of(" \r\n\t")==string::npos,"地址无效");
    Connection stream;
    stream.start(api);
    Reply r;
    r.pin=stream.fingerprint;
    string head=q.method+" "+q.route+" HTTP/1.0\r\nHost: "+api.host+":"+to_string(api.port)+
                "\r\nUser-Agent: SwitchVault/0.2.6\r\nConnection: close\r\nAccept-Encoding: identity\r\n";
    if (!probe && !pair) {
        require(!api.token.empty() && api.token.find_first_of("\r\n ")==string::npos,"请先完成配对");
        head+="Authorization: Bearer "+api.token+"\r\n";
    }
    if (q.method!="GET") {
        Count size=q.prefix.size()+q.suffix.size()+(q.upload.empty()?0:length(q.upload));
        head+="Content-Type: "+q.mime+"\r\nContent-Length: "+to_string(size)+"\r\n";
    }
    // 服务冷启动时可能需要对整包做一遍摘要与解压核验。
    if(q.route.find("/install-index")!=string::npos || q.route.find("/nca/")!=string::npos)
        mbedtls_ssl_conf_read_timeout(&stream.cfg,300000);
    stream.send(head+q.headers+"\r\n");
    stream.send(q.prefix);
    Bytes buffer(16384);
    if (!q.upload.empty()) {
        File f(q.upload,"rb");
        while (size_t n=f.read(buffer.data(),buffer.size())) stream.send(buffer.data(),n);
    }
    stream.send(q.suffix);
    std::unique_ptr<File> target;
    string headers;
    Count read=0,limit=q.maxBytes,expected=0;
    bool sized=false;
    while (true) {
        int n=mbedtls_ssl_read(&stream.ssl,buffer.data(),buffer.size());
        if (n==0 || n==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) break;
        require(n>0,"网络读取中断，已停止传输");
        const char* bytes=(const char*)buffer.data();
        if (!r.status) {
            headers.append(bytes,n);
            auto end=headers.find("\r\n\r\n");
            require(headers.size()<64*1024,"响应头过长");
            if (end==string::npos) continue;
            parseHeaders(r,headers.substr(0,end));
            if (r.status>=300) limit=64*1024;
            if (r.fields.count("content-length")) {
                auto text=r.fields["content-length"];
                require(text.size()<=15 && text.find_first_not_of("0123456789")==string::npos,"响应长度无效");
                expected=std::stoull(text);
                sized=true;
                require(expected<=limit,"数据超过客户端容量限制");
            }
            if (!q.output.empty() && r.status==200) target=std::make_unique<File>(q.output,"wb");
            bytes=headers.data()+end+4;
            n=static_cast<int>(headers.size()-end-4);
        }
        read+=n;
        require(read<=limit && (!sized || read<=expected),"传输长度超限");
        if (target) target->write(bytes,n); else r.body.append(bytes,n);
        if (sized && read==expected) break;
    }
    require(r.status && (!sized || read==expected),"传输未完成，请重试");
    if (target) { target->flush();target->close(); }
    if (r.status>=300 || r.status<200) {
        auto err=Json::parse(r.body,nullptr,false);
        string message=field(err,"message","服务返回错误 "+to_string(r.status));
        if (r.status==401 && !pair) message="授权失效，请在网页重新配对";
        throw std::runtime_error(message);
    }
    return r;
}
}

string Api::probe() const {
    auto reply=perform(*this,Request("GET","/api/v1/health"));
    auto info=reply.json();
    require(info.at("protocol")==1,"服务协议不兼容，请升级客户端");
    require(field(info,"fingerprint")==reply.pin,"服务器标识与 TLS 证书不一致");
    return reply.pin;
}
Json Api::request(const string& method,const string& route,const Json& body) const {
    Request req(method,"/api/v1"+route);
    if (!body.is_null()) req.prefix=body.dump();
    return perform(*this,req).json();
}
Json Api::binding(const string& user) const {
    for (const auto& b:request("GET","/bindings")) if (field(b,"userId")==user) return b;
    return nullptr;
}
Json Api::upload(const Target& t,const string& path,const string& note,const string& op,bool protect) const {
    require(field(binding(t.user),"profileId")==t.profile,"玩家授权或绑定已变化，请在设置中核实");
    auto boundary="vault-"+operation();
    Request req("POST","/api/v1/saves");
    req.mime="multipart/form-data; boundary="+boundary;
    req.headers="Idempotency-Key: "+objectId(op)+"\r\n";
    auto part=[&](const string& key,const string& value) {
        req.prefix+="--"+boundary+"\r\nContent-Disposition: form-data; name=\""+key+"\"\r\n\r\n"+value+"\r\n";
    };
    part("profileId",t.profile); part("titleId",t.id); part("title",t.title);
    part("userId",t.user); part("note",note);
    if (protect) part("protected","true");
    req.prefix+="--"+boundary+"\r\nContent-Disposition: form-data; name=\"file\"; filename=\"backup.zip\"\r\nContent-Type: application/zip\r\n\r\n";
    req.upload=path;
    req.suffix="\r\n--"+boundary+"--\r\n";
    auto result=perform(*this,req).json();
    require(field(result,"archiveSha256")==fileHash(path) && field(result,"titleId")==t.id &&
            field(result,"profileId")==t.profile && result.at("available")==true,"服务器确认内容与备份不符");
    return result;
}
void Api::archive(const Json& source,const string& path) const {
    Request req("GET","/api/v1/saves/"+objectId(field(source,"id"))+"/archive");
    req.maxBytes=source.at("size").get<Count>();
    require(req.maxBytes && req.maxBytes<=maxZip && !exists(path),"下载目标异常或 ZIP 大于 512 MiB");
    req.output=path;
    require(perform(*this,req).status==200 && length(path)==req.maxBytes &&
            fileHash(path)==field(source,"archiveSha256"),"下载的存档未通过校验");
}
string Api::range(const Json& game,Count from,Count amount) const {
    Request req("GET","/api/v1/games/"+objectId(field(game,"id"))+"/content");
    auto sha=field(game,"sha256");
    require(hexId(sha) && amount<=Segments::requestSize,"游戏摘要或长度异常");
    req.headers="Range: bytes="+to_string(from)+"-"+to_string(from+amount-1)+
                "\r\nIf-Range: \""+sha+"\"\r\n";
    req.maxBytes=amount;
    auto reply=perform(*this,req);
    checkRange(reply.status,reply.fields["content-range"],reply.fields["etag"],from,amount,game.at("size"),sha);
    require(reply.body.size()==amount,"下载分段不完整");
    return std::move(reply.body);
}
ContentPlan Api::installIndex(const Json& game) const {
    const string route="/games/"+objectId(field(game,"id"))+"/install-index";
    return ContentPlan::parse(request("GET",route),game);
}
string Api::contentRange(const ContentPlan& plan,const ContentPart& part,Count from,Count n) const {
    require(n && n<=Segments::requestSize && from<part.size && n<=part.size-from &&
            hexId(part.id,32) && hexId(part.sha),"安装分段无效");
    Request req("GET","/api/v1/games/"+objectId(plan.gameId)+"/nca/"+part.id);
    req.maxBytes=n;
    req.headers="Range: bytes="+to_string(from)+"-"+to_string(from+n-1)+
                "\r\nIf-Range: \""+part.sha+"\"\r\n";
    auto reply=perform(*this,req);
    checkRange(reply.status,reply.fields["content-range"],reply.fields["etag"],from,n,part.size,part.sha);
    require(reply.body.size()==n,"安装分段不完整");
    return std::move(reply.body);
}
string Api::cover(const Json& game) const {
    string path=field(game,"cover");
    require(path=="/api/v1/games/"+objectId(field(game,"id"))+"/cover","封面地址无效");
    Request req("GET",path);
    req.maxBytes=4*MiB;
    return perform(*this,req).body;
}
}
