#pragma once
// 仅供 Linux 上的 FAT32 隔离测试。保留 Worker 的线程入口、启动与等待边界。
#include <cstddef>
#include <cstdint>
#include <thread>

using u64=std::uint64_t;
using Result=std::uint32_t;
struct AccountUid {};
struct FsSaveDataInfo {};
inline bool R_FAILED(Result rc) { return rc!=0; }

struct Thread {
    void (*entry)(void*)=nullptr;
    void* arg=nullptr;
    std::thread handle;
};
inline Result threadCreate(Thread* thread,void (*entry)(void*),void* arg,void*,std::size_t,int,int) {
    if (!entry || thread->handle.joinable()) return 1;
    thread->entry=entry;
    thread->arg=arg;
    return 0;
}
inline Result threadStart(Thread* thread) {
    if (!thread->entry || thread->handle.joinable()) return 1;
    try { thread->handle=std::thread(thread->entry,thread->arg); }
    catch (...) { return 1; }
    return 0;
}
inline Result threadWaitForExit(Thread* thread) {
    if (thread->handle.joinable()) thread->handle.join();
    return 0;
}
inline Result threadClose(Thread* thread) {
    if (thread->handle.joinable()) return 1;
    thread->entry=nullptr;
    thread->arg=nullptr;
    return 0;
}
