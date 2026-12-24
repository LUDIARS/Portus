// Domain: postgres-client
// Slot accounting and idle reuse of the pool without a server. Sessions are libpq handles that never
// connected, so the tests decide what the lease would keep instead of reading a live session state.
#include "test.hpp"
#include <chrono>
#include <stdexcept>
#include <thread>
#include "pool_state.hpp"

namespace {
using namespace portus;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

PostgresPolicy policy(std::chrono::milliseconds idle_timeout) {
    return {2, 10s, 7000ms, 0s, idle_timeout, 10s, ""};
}

// An unknown option stops libpq while parsing, before any lookup or socket, leaving a CONNECTION_BAD handle.
pg::PgHandle dummy_session() {
    pg::PgHandle handle(PQconnectStart("portus_unknown_option=1"), PQfinish);
    if (!handle) throw std::runtime_error("Could not allocate a libpq handle");
    return handle;
}

pg::PgHandle no_session() { return pg::PgHandle(nullptr, PQfinish); }

bool wait_times_out(pg::PoolState& state) {
    try {
        state.checkout(Clock::now() + 20ms);
    } catch (const DbTimeout&) {
        return true;
    }
    return false;
}

TEST(pg_pool_state_reuse, "Reuse the newest idle session first and account for every slot") {
    pg::PoolState state("postgresql://unused.invalid/portus", policy(1h));
    // Fresh slots come back empty: the lease connects them.
    CHECK(!state.checkout(Clock::now() + 1s));
    CHECK(!state.checkout(Clock::now() + 1s));
    CHECK(wait_times_out(state));

    auto first = dummy_session();
    auto second = dummy_session();
    const PGconn* const older = first.get();
    const PGconn* const newer = second.get();
    state.checkin(std::move(first), true);
    state.checkin(std::move(second), true);
    auto reused = state.checkout(Clock::now() + 1s);
    CHECK(reused.get() == newer);
    auto next = state.checkout(Clock::now() + 1s);
    CHECK(next.get() == older);
    CHECK(wait_times_out(state));

    // A session the lease does not keep (inside a transaction, broken) is closed and frees its slot.
    state.checkin(std::move(reused), false);
    auto fresh = state.checkout(Clock::now() + 1s);
    CHECK(!fresh);
    CHECK(wait_times_out(state));
    // A failed connection attempt returns its slot with an empty handle.
    state.checkin(std::move(fresh), false);
    state.checkin(std::move(next), false);
    CHECK(state.wait_drained(Clock::now() + 1s));
}

TEST(pg_pool_state_expiry, "Close every idle session once the newest one has outlived idle_timeout") {
    pg::PoolState state("postgresql://unused.invalid/portus", policy(1ms));
    CHECK(!state.checkout(Clock::now() + 1s));
    CHECK(!state.checkout(Clock::now() + 1s));
    state.checkin(dummy_session(), true);
    state.checkin(dummy_session(), true);
    std::this_thread::sleep_for(20ms);
    // Neither expired session is handed out; both slots are released before the new one is counted.
    CHECK(!state.checkout(Clock::now() + 1s));
    CHECK(!state.checkout(Clock::now() + 1s));
    CHECK(wait_times_out(state));
    state.checkin(no_session(), false);
    state.checkin(no_session(), false);
    CHECK(state.wait_drained(Clock::now() + 1s));
}

TEST(pg_pool_state_close, "Close idle sessions, refuse checkouts and discard sessions returned after close") {
    pg::PoolState state("postgresql://unused.invalid/portus", policy(1h));
    CHECK(!state.checkout(Clock::now() + 1s));
    CHECK(!state.checkout(Clock::now() + 1s));
    state.checkin(dummy_session(), true);
    state.close();
    // The idle session's slot is released at once; the leased one is still out.
    CHECK(!state.wait_drained(Clock::now() + 20ms));
    bool refused = false;
    try {
        state.checkout(Clock::now() + 1s);
    } catch (const std::logic_error&) {
        refused = true;
    }
    CHECK(refused);
    // Returned after close: closed even though the lease would keep it.
    state.checkin(dummy_session(), true);
    CHECK(state.wait_drained(Clock::now() + 1s));
}

TEST(pg_pool_state_reusable, "Do not reuse a session that is not connected") {
    const auto broken = dummy_session();
    CHECK(PQstatus(broken.get()) == CONNECTION_BAD);
    CHECK(!pg::reusable(*broken));
}
}
