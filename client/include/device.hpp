#pragma once
#include "engine.hpp"
#include <switch.h>
namespace sv {
inline const string home="sdmc:/switch/switch-vault";
void check(Result,const string&);
Count sdFree();
string hos();
struct User {
    AccountUid uid;
    string key,name;
};
struct Game {
    u64 app=0;
    string id,title,version;
    std::map<string,FsSaveDataInfo> owners;
    bool shared=false;
    Installation installed;
    string icon;
    string picture() const;
    Target target(const User&,const string& profile,const string& pin) const;
};
struct Device {
    bool accounts=false,ns=false,net=false;
    std::vector<User> users;
    std::vector<Game> games;
    string diagnostics;
    Device();
    ~Device();
    void enumerate();
};
Installation checkInstalled(u64);
Mount mountSave(const Target&,const User&);
}
