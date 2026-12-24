// Domain: postgres-client
#pragma once
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>
#include "portus/postgres.hpp"
#include "wire.hpp"

namespace portus::pg {
// True when a returned session may be reused: still connected and outside any transaction.
bool reusable(const PGconn& connection) noexcept;
// Whether an idle session is still there. Looks only at what already arrived, so it costs no round trip: a server that
// restarted or ended the session has closed the socket by then.
bool still_open(PGconn& connection) noexcept;

// Slot accounting and idle sessions shared by the pool, its leases and its connection attempts.
// Leases and attempts hold it by shared_ptr, so it outlives the PostgresPool object if they do.
// Thread-safety: thread-safe — mutex_ guards the slots and the idle list.
class PoolState {
public:
    PoolState(std::string database_url, PostgresPolicy pool_policy);

    // Reserve a slot: a live idle session, or an empty handle the caller must connect.
    // Throws DbTimeout when no slot frees up in time and std::logic_error once closed.
    PgHandle checkout(DbDeadline deadline);
    // Return a slot. connection is kept for reuse only when keep is true and the pool is still open;
    // otherwise it is closed. An empty handle returns the slot of a failed or discarded session.
    void checkin(PgHandle connection, bool keep);
    // Refuse further checkouts and close idle sessions.
    void close();
    // Wait until every slot has been returned.
    bool wait_drained(DbDeadline deadline);

    const std::string url;
    const PostgresPolicy policy;

private:
    struct Idle {
        PgHandle connection;
        DbDeadline expires;
    };
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<Idle> idle_;  // reserved to capacity, so checkin never reallocates
    std::size_t total_ = 0;
    bool closed_ = false;
};
}
