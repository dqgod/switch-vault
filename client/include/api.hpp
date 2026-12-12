#pragma once
#include "engine.hpp"
#include "content_plan.hpp"
namespace sv {
struct Api {
    string host;
    int port;
    string pin,token;
    string probe() const;
    Json request(const string& method,const string& route,const Json& payload = nullptr) const;
    Json upload(const Target&,const string& path,const string& note,const string& op,bool protect) const;
    void archive(const Json& selected,const string& path) const;
    string range(const Json& game,Count offset,Count amount) const;
    ContentPlan installIndex(const Json&) const;
    string contentRange(const ContentPlan&,const ContentPart&,Count,Count) const;
    string cover(const Json& game) const;
    Json binding(const string& userId) const;
};
}
