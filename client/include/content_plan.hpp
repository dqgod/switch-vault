#pragma once
#include "engine.hpp"

namespace sv {
struct ContentPart {
    string id,sha;
    Count size;
    uint8_t type;
};
struct ContentPlan {
    string gameId,sha;
    uint64_t title;
    uint32_t version;
    Count size,installedSize;
    bool requiresRightsCheck=true;
    Json snapshot;
    std::vector<ContentPart> parts;
    static ContentPlan parse(const Json& index,const Json& game);
    Bytes databaseEntry(const Bytes& cnmt,uint32_t systemVersion) const;
    string directory(const string& home) const;
    Segments segments(const string& home,const ContentPart&) const;
    Count cached(const string& home) const;
    void discard(const string& home) const;
    void copyCached(const string& home,const ContentPart&,const std::function<void(const ContentPart&,Count,const string&)>&) const;
};
Bytes decodeHex(const string&);
using ReadPart=std::function<string(const ContentPart&,Count,Count)>;
using SavePart=std::function<void(const ContentPart&,Count,const string&)>;
void copyPart(const ContentPart&,const ReadPart&,const SavePart&);
}
