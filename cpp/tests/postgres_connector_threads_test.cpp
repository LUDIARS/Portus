// Domain: postgres-client
// Threads of connection attempts. Thread creation is injected so the exhausted-OS path runs without
// exhausting anything.
#include "test.hpp"
#include <atomic>
#include <memory>
#include <system_error>
#include <thread>
#include "connector_threads.hpp"

namespace {
using namespace portus;

// Creates real threads until told to fail like std::thread on an exhausted system. Counts bodies that
// returned, which includes ConnectorThreads marking its entry finished.
struct Spawner {
    std::atomic<bool> fail{false};
    std::atomic<int> returned{0};
};

TEST(pg_connector_spawn_failure, "Propagate a failed thread creation after joining reaped threads") {
    Spawner spawner;
    pg::ConnectorThreads threads([&spawner](std::function<void()> body) {
        if (spawner.fail) throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
        return std::thread([&spawner, body = std::move(body)] {
            body();
            ++spawner.returned;
        });
    });
    std::atomic<int> ran{0};
    threads.start([&ran] { ++ran; });
    // The first thread is now finished but not joined, so the next start reaps it before creating a thread.
    CHECK(testing::wait_until([&spawner] { return spawner.returned.load() == 1; }));

    spawner.fail = true;
    const auto held = std::make_shared<int>(0);
    bool failed = false;
    try {
        // Destroying the reaped, still joinable thread during unwinding would terminate the process here.
        threads.start([held] { (void)held; });
    } catch (const std::system_error&) {
        failed = true;
    }
    CHECK(failed);
    // The task was dropped without running, releasing what it held (a pool slot, in the pool).
    CHECK_EQ(held.use_count(), 1L);

    spawner.fail = false;
    threads.start([&ran] { ++ran; });
    threads.join_all();
    CHECK_EQ(ran.load(), 2);
}

TEST(pg_connector_join_all, "Join running and finished attempts and accept new ones afterwards") {
    pg::ConnectorThreads threads;
    std::atomic<int> ran{0};
    for (int attempt = 0; attempt < 4; ++attempt) threads.start([&ran] { ++ran; });
    threads.join_all();
    CHECK_EQ(ran.load(), 4);
    threads.start([&ran] { ++ran; });
    threads.join_all();
    CHECK_EQ(ran.load(), 5);
}
}
