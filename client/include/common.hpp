#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace sv {
using Json = nlohmann::json;
using std::string;
using std::to_string;
using Bytes = std::vector<unsigned char>;
using Count = std::uint64_t;
constexpr Count MiB = 1024ull * 1024, GiB = 1024 * MiB;
constexpr Count maxArchive = 1024 * MiB, maxZip = 512 * MiB, maxFiles = 10000;
inline void require(bool ok, const string& why) {
    if (!ok) throw std::runtime_error(why);
}
inline string lower(string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}
inline string singleLine(const string& s,size_t limit=256) {
    string out;
    size_t count=0;
    for (size_t i=0;i<s.size();) {
        unsigned char c=s[i];
        if (count==limit) break;
        size_t next=i+1;
        while (next<s.size() && (static_cast<unsigned char>(s[next])&0xc0)==0x80) ++next;
        if (c<=32 || c==127 || s.compare(i,3,"\xe2\x80\xa8")==0 || s.compare(i,3,"\xe2\x80\xa9")==0) {
            if (!out.empty() && out.back()!=' ') { out+=' '; ++count; }
        } else { out.append(s,i,next-i); ++count; }
        i=next;
    }
    if (!out.empty() && out.back()==' ') out.pop_back();
    return out;
}
inline bool hexId(const string& s, size_t len = 64) {
    return s.size() == len && s.find_first_not_of("0123456789abcdefABCDEF") == string::npos;
}
inline string objectId(const string& s) {
    require(!s.empty() && s.size() <= 128 &&
            s.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") == string::npos,
            "服务器记录编号不合法");
    return s;
}
inline string field(const Json& j, const string& key, string fallback = {}) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<string>() : fallback;
}
string hex(const void*, size_t);
string operation();
string human(Count n);
string digest(const void*, size_t);
inline string hash(const string& s) { return digest(s.data(),s.size()); }
class Sha {
    struct State;
    std::unique_ptr<State> state;
public:
    Sha();
    ~Sha();
    void update(const void*, size_t);
    string finish();
};

struct File {
    FILE* f = nullptr;
    File(const string&, const char*);
    ~File();
    File(const File&) = delete;
    void write(const void*, size_t);
    void flush();
    void close();
    size_t read(void*, size_t);
};
struct Node { string name; bool dir; };
std::vector<Node> list(const string& dir);
bool exists(const string&);
void dir(const string&);
void erase(const string&,bool directory = false);
Count length(const string&);
string fileHash(const string&);
void renameFile(const string&,const string&);

// 双槽记录。每次仅覆盖较旧的槽，校验成功后才继续下一步。
struct Journal {
    string path;
    explicit Journal(string p) : path(std::move(p)) {}
    Json latest() const;
    void put(const Json&) const;
};
struct Entry {
    Count size = 0;
    string sha;
    bool folder() const { return sha.empty(); }
    bool operator==(const Entry& b) const {return size == b.size && sha == b.sha;}
};
struct Tree {
    std::map<string,Entry> nodes;
    Count bytes = 0;
    Json manifest(const string& titleId,const string& version,const string& note) const;
    string identity() const;
};
Tree scan(const string&);
void pack(const string& root, const string& zip, const Tree&, const Json& manifest);
Tree inspect(const string& archive, const string& titleId);
void replace(const string& root, const string& zip, const Tree& current,const Tree& next,const string& titleId);

}
