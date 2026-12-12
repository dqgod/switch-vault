#pragma once
#include "common.hpp"

namespace sv {
// 任务号只在原服务器和原设备内有效。只保留一次任务最新的未确认状态。
// 下载线程与应用层不会同时操作该队列。心跳线程只使用主线程读取的快照。
inline void queueReport(const Journal& box,const Json& item) {
    auto queue=box.latest();
    if (queue.is_null()) queue=Json::array();
    require(queue.is_array(),"离线任务记录异常，已保留现场");
    auto same=[&](const Json& record) {
        return field(record,"id")==field(item,"id") &&
               field(record,"server")==field(item,"server") &&
               field(record,"device")==field(item,"device") &&
               field(record,"credential")==field(item,"credential");
    };
    for (const auto& old:queue) if (same(old)) {
        const auto state=field(old.at("payload"),"status");
        if (state=="done" || state=="canceled" ||
            old.value("sequence",Count(0))>item.value("sequence",Count(0))) return;
    }
    queue.erase(std::remove_if(queue.begin(),queue.end(),same),queue.end());
    queue.push_back(item);
    box.put(queue);
}
inline string reportPath(const Json& item) {
    Count sequence=item.value("sequence",Count(0));
    return "/device-tasks/"+objectId(field(item,"id"))+(sequence?"?seq="+to_string(sequence):"");
}
inline bool reportMatches(const Json& item,const string& server,const string& device,const string& token) {
    if (server.empty() || device.empty() || token.empty() || field(item,"server")!=server) return false;
    if (!field(item,"credential").empty())
        return field(item,"credential")==hash(token) && field(item,"device").empty();
    return field(item,"device")==device;
}
}
