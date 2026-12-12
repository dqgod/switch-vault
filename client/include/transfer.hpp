#pragma once
#include "api.hpp"
#include "device.hpp"
#include <atomic>
#include <chrono>
namespace sv {
using Clock=std::chrono::steady_clock;
inline Count nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

class Worker {
    Thread thread{};
    std::exception_ptr error;
    std::function<void()> action;
    std::atomic<bool> done{false};
    static void run(void*);
public:
    bool active=false;
    ~Worker();
    void start(std::function<void()>);
    bool ended() const { return done.load(); }
    void join();
};
struct Transfer {
    Json job;
    std::atomic<Count> bytes{0},speed{0},checked{0};
    std::atomic<bool> pause{false},checking{false};
    Worker worker;
    Journal index{home+"/download"};
    void load();
    Count total() const;
    void start(const Api&,const Json& game);
    void stage(const Api&,const Json& game,const ContentPlan&,const string& user);
    void cancel(const Api&);
    void completeInstall();
    void finish();
    string status() const;
    ~Transfer();
private:
    bool verified=false; // Worker result, read only after join().
    Count reportCount=0;
    void begin(const Api&,const Json& game,const ContentPlan*,const string& user);
    void clear();
    void report(const Api&,const string&,const string& message={});
    void download(const Api&);
    Segments files() const;
};
}
