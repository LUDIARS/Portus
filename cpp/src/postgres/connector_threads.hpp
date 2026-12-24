// Domain: postgres-client
#pragma once
#include <functional>
#include <list>
#include <mutex>
#include <thread>

namespace portus::pg {
// Joinable threads for connection attempts, so no attempt outlives the pool that started it.
// Each attempt holds a pool slot, so at most capacity threads run at once.
// Thread-safety: thread-safe — mutex_ guards entries_, and threads are joined outside the lock.
class ConnectorThreads {
public:
    // Creates the OS thread that runs body. The pool uses std::thread; tests inject a failing one.
    using Spawn = std::function<std::thread(std::function<void()> body)>;

    ConnectorThreads();
    explicit ConnectorThreads(Spawn spawn);
    ConnectorThreads(const ConnectorThreads&) = delete;
    ConnectorThreads& operator=(const ConnectorThreads&) = delete;
    ~ConnectorThreads();

    // Run task on a new thread after joining threads that already finished. task must not throw.
    // When no thread can be created, task is destroyed without running and the failure (std::system_error
    // from std::thread) propagates. Threads reaped by this call are joined on that path too.
    void start(std::function<void()> task);
    // Join every thread started so far, waiting for running ones.
    void join_all();

private:
    struct Entry {
        std::thread thread;
        bool finished = false;
    };
    const Spawn spawn_;
    std::mutex mutex_;
    std::list<Entry> entries_;
};
}
