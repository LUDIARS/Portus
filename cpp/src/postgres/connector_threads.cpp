// Domain: postgres-client
#include "connector_threads.hpp"
#include <utility>

namespace portus::pg {
ConnectorThreads::ConnectorThreads()
    : ConnectorThreads([](std::function<void()> body) { return std::thread(std::move(body)); }) {}

ConnectorThreads::ConnectorThreads(Spawn spawn) : spawn_(std::move(spawn)) {}

ConnectorThreads::~ConnectorThreads() {
    join_all();
}

void ConnectorThreads::start(std::function<void()> task) {
    // Finished threads are still joinable, and destroying a joinable std::thread terminates the process.
    // Declared before the lock, so they are joined after it is released, also while an exception unwinds.
    struct Reaped {
        std::list<Entry> entries;
        Reaped() = default;
        Reaped(const Reaped&) = delete;
        Reaped& operator=(const Reaped&) = delete;
        ~Reaped() {
            for (auto& entry : entries) entry.thread.join();
        }
    } reaped;
    const std::lock_guard lock(mutex_);
    for (auto entry = entries_.begin(); entry != entries_.end();) {
        const auto current = entry++;
        if (current->finished) reaped.entries.splice(reaped.entries.end(), entries_, current);
    }
    const auto entry = entries_.emplace(entries_.end());
    try {
        // The thread blocks on mutex_ before marking itself, so the assignment completes first.
        entry->thread = spawn_([this, entry, work = std::move(task)]() mutable {
            work();
            work = nullptr;  // release captured state, which may return a pool slot, before finishing
            const std::lock_guard done(mutex_);
            entry->finished = true;
        });
    } catch (...) {
        entries_.erase(entry);
        throw;
    }
}

void ConnectorThreads::join_all() {
    std::list<Entry> running;
    {
        const std::lock_guard lock(mutex_);
        running.swap(entries_);
    }
    // Spliced entries keep their addresses, so a finishing thread still marks its own entry.
    for (auto& entry : running) {
        if (entry.thread.joinable()) entry.thread.join();
    }
}
}
