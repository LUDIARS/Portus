// Domain: postgres-client
#include "pool_state.hpp"
#include <utility>
#include "portus/socket.hpp"

namespace portus::pg {
using Clock = std::chrono::steady_clock;

bool reusable(const PGconn& connection) noexcept {
    return PQstatus(&connection) == CONNECTION_OK && PQtransactionStatus(&connection) == PQTRANS_IDLE;
}

bool still_open(PGconn& connection) noexcept {
    // The farewell of a stopping server and the end of the stream may take two reads.
    for (int reads = 0; reads < 8; ++reads) {
        const int socket = PQsocket(&connection);
        if (socket < 0) return false;
        if (wait_socket(static_cast<socket_t>(socket), kRead, 0) == 0) return reusable(connection);
        if (PQconsumeInput(&connection) == 0) return false;
    }
    return false;  // Nothing should keep talking on an idle session.
}

PoolState::PoolState(std::string database_url, PostgresPolicy pool_policy)
    : url(std::move(database_url)), policy(std::move(pool_policy)) {
    idle_.reserve(policy.capacity);
}

PgHandle PoolState::checkout(DbDeadline deadline) {
    std::vector<Idle> expired;  // closed after the lock is released
    {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_until(lock, deadline,
                                 [&] { return closed_ || !idle_.empty() || total_ < policy.capacity; }))
            throw DbTimeout("PostgreSQL pool wait expired");
        if (closed_) throw std::logic_error("PostgreSQL pool closed");
        require_time(deadline);
        if (!idle_.empty() && Clock::now() < idle_.back().expires) {
            auto connection = std::move(idle_.back().connection);
            idle_.pop_back();
            return connection;
        }
        // The newest idle session expired, so every older one did too. Release all of their slots.
        expired.reserve(idle_.size());
        for (auto& entry : idle_) expired.push_back(std::move(entry));
        total_ -= idle_.size();
        idle_.clear();
        ++total_;
    }
    if (!expired.empty()) changed_.notify_all();
    return PgHandle(nullptr, PQfinish);
}

void PoolState::checkin(PgHandle connection, bool keep) {
    if (!keep) connection.reset();
    {
        const std::lock_guard lock(mutex_);
        if (connection && !closed_) {
            idle_.push_back({std::move(connection), Clock::now() + policy.idle_timeout});
        } else {
            --total_;
        }
    }
    // Acquirers and a draining close wait on the same condition.
    changed_.notify_all();
}

void PoolState::close() {
    std::vector<Idle> idle;  // closed after the lock is released
    {
        const std::lock_guard lock(mutex_);
        closed_ = true;
        total_ -= idle_.size();
        idle.swap(idle_);
    }
    changed_.notify_all();
}

bool PoolState::wait_drained(DbDeadline deadline) {
    std::unique_lock lock(mutex_);
    return changed_.wait_until(lock, deadline, [&] { return total_ == 0; });
}
}
