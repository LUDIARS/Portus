// Domain: postgres-client
#include "test.hpp"
#include <string>
#include "portus/postgres.hpp"

namespace {
using namespace portus;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

PostgresPolicy policy() { return {2, 10s, 7000ms, 15s, 30s, 10s, "portus_test"}; }

TEST(pg_pool_configuration, "Refuse an invalid URL or policy before any connection") {
    bool rejected_url = false;
    try { PostgresPool pool("", policy()); }
    catch (const std::invalid_argument&) { rejected_url = true; }
    CHECK(rejected_url);
    auto invalid = policy();
    invalid.capacity = 0;
    bool rejected_policy = false;
    try { PostgresPool pool("postgresql://unused.invalid/portus", invalid); }
    catch (const std::invalid_argument&) { rejected_policy = true; }
    CHECK(rejected_policy);
}

TEST(pg_pool_expired, "Fail an expired acquisition with DbTimeout before connecting") {
    PostgresPool pool("postgresql://unused.invalid/portus", policy());
    bool timed_out = false;
    try { pool.acquire(Clock::now()); }
    catch (const DbTimeout&) { timed_out = true; }
    CHECK(timed_out);
}

TEST(pg_pool_close, "Drain an unused pool at once and refuse leases after close") {
    PostgresPool pool("postgresql://unused.invalid/portus", policy());
    CHECK(pool.close(Clock::now() + 1s));
    bool refused = false;
    try { pool.acquire(Clock::now() + 1s); }
    catch (const std::logic_error&) { refused = true; }
    CHECK(refused);
    CHECK(pool.close(Clock::now() + 1s));
}

TEST(pg_pool_attempt_joined, "Bound a failing connection attempt and drain its slot before close returns") {
    auto bounded = policy();
    bounded.connect_timeout = 300ms;
    // Nothing serves port 1 on the loopback, so the attempt fails or reaches its deadline.
    PostgresPool pool("postgresql://127.0.0.1:1/portus_test", bounded);
    bool failed = false;
    try { pool.acquire(Clock::now() + 2s); }
    catch (const DbTimeout&) { failed = true; }
    catch (const DbDisconnected&) { failed = true; }
    CHECK(failed);
    CHECK(pool.close(Clock::now() + 5s));
}
}
