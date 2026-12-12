#include "common.hpp"
#include <cerrno>
#ifdef __SWITCH__
#include <switch.h>
#elif defined(__linux__)
#include <mbedtls/sha256.h>
#include <sys/random.h>
#endif
#if defined(__SWITCH__) || defined(__linux__)
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <filesystem>
#include <io.h>
namespace fs = std::filesystem;
#endif

namespace sv {
string hex(const void* ptr,size_t len) {
    const auto* data = static_cast<const unsigned char*>(ptr);
    static const char digits[] = "0123456789abcdef";
    string s;
    for (size_t i=0; i<len; i++) {
        s += digits[data[i]>>4];
        s += digits[data[i]&15];
    }
    return s;
}
string human(Count n) {
    char buf[40];
    if (n >= GiB) std::snprintf(buf,sizeof buf,"%.2f GiB",double(n)/GiB);
    else if (n >= MiB) std::snprintf(buf,sizeof buf,"%.1f MiB",double(n)/MiB);
    else if (n >= 1024) std::snprintf(buf,sizeof buf,"%.1f KiB",double(n)/1024);
    else std::snprintf(buf,sizeof buf,"%u B",unsigned(n));
    return buf;
}
string operation() {
    unsigned char b[16];
#ifdef __SWITCH__
    randomGet(b,sizeof b);
#elif defined(__linux__)
    require(getentropy(b,sizeof b)==0,"随机数失败");
#else
    require(BCryptGenRandom(nullptr,b,sizeof b,BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0,"随机数失败");
#endif
    return hex(b,sizeof b);
}
struct Sha::State {
#ifdef __SWITCH__
    Sha256Context ctx;
    State() { sha256ContextCreate(&ctx); }
#elif defined(__linux__)
    mbedtls_sha256_context ctx;
    State() {
        mbedtls_sha256_init(&ctx);
        require(mbedtls_sha256_starts_ret(&ctx,0)==0,"SHA-256 初始化失败");
    }
    ~State() {mbedtls_sha256_free(&ctx);}
#else
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE ctx = nullptr;
    State() {
        require(!BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0) &&
                !BCryptCreateHash(alg,&ctx,nullptr,0,nullptr,0,0),"SHA-256 初始化失败");
    }
    ~State() { BCryptDestroyHash(ctx); BCryptCloseAlgorithmProvider(alg,0); }
#endif
};
Sha::Sha():state(new State) {}
Sha::~Sha() = default;
void Sha::update(const void* b,size_t n) {
#ifdef __SWITCH__
    sha256ContextUpdate(&state->ctx,b,n);
#elif defined(__linux__)
    require(mbedtls_sha256_update_ret(&state->ctx,static_cast<const unsigned char*>(b),n)==0,"读取校验数据失败");
#else
    require(n <= UINT32_MAX && !BCryptHashData(state->ctx,(PUCHAR)b,(ULONG)n,0),"读取校验数据失败");
#endif
}
string Sha::finish() {
    alignas(8) unsigned char b[32];
#ifdef __SWITCH__
    sha256ContextGetHash(&state->ctx,b);
#elif defined(__linux__)
    require(mbedtls_sha256_finish_ret(&state->ctx,b)==0,"校验失败");
#else
    require(!BCryptFinishHash(state->ctx,b,sizeof b,0),"校验失败");
#endif
    return hex(b,sizeof b);
}
string digest(const void* b,size_t n) { Sha h; h.update(b,n); return h.finish(); }

File::File(const string& p,const char* mode) {
#if defined(__SWITCH__) || defined(__linux__)
    f = std::fopen(p.c_str(),mode);
#else
    f = _wfopen(fs::u8path(p).c_str(),fs::u8path(mode).c_str());
#endif
    require(f != nullptr,"无法打开文件，请检查空间和权限");
}
File::~File() { if (f) std::fclose(f); }
void File::write(const void* b,size_t n) {
    require(std::fwrite(b,1,n,f)==n,"写入失败，请检查可用空间");
}
void File::flush() {
    require(std::fflush(f)==0,"写入未完成");
#if defined(__SWITCH__) || defined(__linux__)
    require(fsync(fileno(f))==0,"文件同步失败");
#else
    require(_commit(_fileno(f))==0,"文件同步失败");
#endif
}
void File::close() {
    FILE* fp = f;
    f = nullptr;
    require(std::fclose(fp)==0,"关闭文件失败");
}
size_t File::read(void* b,size_t n) {
    size_t got = std::fread(b,1,n,f);
    require(!std::ferror(f),"读取文件失败");
    return got;
}
string fileHash(const string& p) {
    Sha h;
    File f(p,"rb");
    Bytes b(128*1024);
    while (size_t n = f.read(b.data(),b.size())) h.update(b.data(),n);
    return h.finish();
}
void renameFile(const string& a,const string& b) {
    require(std::rename(a.c_str(),b.c_str())==0,"文件归档失败，已保留现场");
}
#if defined(__SWITCH__) || defined(__linux__)
static struct stat info(const string& p) {
    struct stat st{};
    require(stat(p.c_str(),&st)==0,"文件信息不可用");
    return st;
}
Count length(const string& p) {return info(p).st_size;}
bool exists(const string& p) {
    struct stat st{};
    if (stat(p.c_str(),&st)==0) return true;
    require(errno==ENOENT,"文件状态不可用");
    return false;
}
void dir(const string& p) {
    if (mkdir(p.c_str(),0700)) require(errno==EEXIST && S_ISDIR(info(p).st_mode),"无法创建工作目录");
}
void erase(const string& p,bool directory) {
    require((directory ? rmdir(p.c_str()) : unlink(p.c_str()))==0,"移除文件失败");
}
std::vector<Node> list(const string& root) {
    std::vector<Node> out;
    std::unique_ptr<DIR,decltype(&closedir)> d(opendir(root.c_str()),&closedir);
    require(bool(d),"不能打开目标目录");
    while (true) {
        errno=0;
        auto* item = readdir(d.get());
        if (!item) {
            require(!errno || errno==ENOENT,"目录读取不完整");
            break;
        }
        string name = item->d_name;
        if (name=="." || name=="..") continue;
        auto st=info(root + (root.back()=='/' ? "" : "/") + name);
        require(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode),"存在特殊文件");
        out.push_back({name,bool(S_ISDIR(st.st_mode))});
        require(out.size()<=maxFiles,"文件数量超限");
    }
    return out;
}
#else
Count length(const string& p) { return fs::file_size(fs::u8path(p)); }
bool exists(const string& p) {return fs::exists(fs::u8path(p)); }
void dir(const string& p) { fs::create_directory(fs::u8path(p)); }
void erase(const string& p,bool directory) {
    const auto path=fs::u8path(p);
    require(!fs::is_symlink(path) && fs::is_directory(path)==directory && fs::remove(path),"移除失败");
}
std::vector<Node> list(const string& root) {
    std::vector<Node> out;
    for (const auto& entry:fs::directory_iterator(fs::u8path(root))) {
        require(!entry.is_symlink() && (entry.is_regular_file() || entry.is_directory()),"拒绝特殊文件");
        out.push_back({entry.path().filename().u8string(),entry.is_directory()});
    }
    return out;
}
#endif

static Json readSlot(const string& path) {
    Count n=length(path);
    require(n<4*MiB && n>64,"记录长度有误");
    File f(path,"rb");
    string data(n,' ');
    require(f.read(data.data(),n)==n && hash(data.substr(64))==data.substr(0,64),"记录校验失败");
    return Json::parse(data.substr(64));
}
static Json newest(const string& path) {
    Json record;
    bool found=false;
    for (int i=0;i<2;i++) {
        auto slot = path + "." + to_string(i);
        if (!exists(slot)) continue;
        found=true;
        try {
            auto data=readSlot(slot);
            if (record.is_null() || data.at("seq")>record.at("seq")) record=std::move(data);
        } catch (...) {}
    }
    require(!found || !record.is_null(),"本地记录已损坏，停止写入。请保留项目目录");
    return record;
}
Json Journal::latest() const {
    Json j=newest(path);
    return j.is_null() ? j : j.at("value");
}
void Journal::put(const Json& value) const {
    auto previous=newest(path);
    Count seq=previous.is_null() ? 1 : previous.at("seq").get<Count>()+1;
    auto slot=path+"."+to_string(seq%2);
    string data=Json{{"seq",seq},{"value",value}}.dump();
    data=hash(data)+data;
    require(data.size()<4*MiB,"记录超出容量");
    File f(slot,"wb");
    f.write(data.data(),data.size());
    f.flush();
    f.close();
    require(readSlot(slot).at("value")==value,"本地记录复核失败");
}
}
