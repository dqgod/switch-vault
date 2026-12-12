#pragma once
#include "common.hpp"
namespace sv {
using Action = std::function<void(const string&, Count)>;
enum class Access { Inspect, Preflight, Write };
using Mount = std::function<void(Access, Action)>;

struct Installation {
    bool known=false, installed=false, sd=false;
    uint32_t version=0;
};
enum class InstallState { Unsupported, Failed, Pending, Verified };
InstallState installedState(bool supported,bool writeOk,const Installation& actual,uint32_t expected);
void checkCapacity(Count free,Count total,Count cached);
void checkRange(int status,const string& range,const string& etag,Count from,Count len,
                Count total,const string& digest);
struct Segments {
    string root;
    Count total;
    string expected;
    static constexpr Count partSize=256*MiB;
    static constexpr Count requestSize=4*MiB;
    string part(Count index) const;
    Count offset() const;
    void append(Count from,const string& bytes);
    void verify(const std::function<void(Count)>& progress) const;
    void cancel() const;
};
struct Target {
    string user,profile,id,title,version,saveDataId,server;
    Json key() const;
};
using Protect = std::function<Json(const string&,const string&)>;
struct Restore {
    string home;
    Target target;
    Mount mount;
    string reviewed{};
    std::function<void(const Json&,const string&)> onResult{};
    string device{};
    Journal pending() const { return Journal(home+"/pending"); }
    Journal last() const;
    string compare(const Json& selected,const string& incoming) const;
    void run(const Json& selected,const string& incoming,Count free,const Protect& protect);
    string resolve(bool allowLocalRollback);
private:
    void write(const string&,const Tree&,const string&,bool* started=nullptr);
    void rollback(const Json&,const string& reviewedIdentity={});
    void finish(const Json&,const string& state);
    void completed(const Json&);
    Tree current();
};
}
