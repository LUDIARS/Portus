// Domain: postgres-client
#include "portus/postgres.hpp"
#include <algorithm>
#include <future>
#include <system_error>
#include <utility>
#include "connect.hpp"
#include "connection.hpp"
#include "connector_threads.hpp"
#include "policy.hpp"
#include "pool_state.hpp"

namespace portus {
namespace {
using Clock = std::chrono::steady_clock;

// A pool slot with its session. Destruction returns the slot, keeping only a clean idle session.
class Lease final : public pg::PostgresConnection {
public:
    Lease(std::shared_ptr<pg::PoolState> state, DbDeadline deadline)
        : PostgresConnection(state->policy.statement_timeout), state_(std::move(state)) {
        connection_ = state_->checkout(deadline);
        // Sessions the server has closed give their slots back, so a restart costs no caller a failed statement.
        while (connection_ && !pg::still_open(*connection_)) {
            state_->checkin(std::move(connection_), false);
            connection_ = state_->checkout(deadline);
        }
    }
    ~Lease() override {
        const bool keep = connection_ && pg::reusable(*connection_);
        state_->checkin(std::move(connection_), keep);
    }
    Lease(const Lease&) = delete;
    Lease& operator=(const Lease&) = delete;

    bool connected() const noexcept { return connection_ != nullptr; }
    void connect(DbDeadline deadline) {
        connection_ = pg::connect_postgres(state_->url, state_->policy, deadline);
    }

private:
    std::shared_ptr<pg::PoolState> state_;
};

std::shared_ptr<pg::PoolState> make_state(std::string url, PostgresPolicy policy) {
    pg::validate_url(url);
    pg::validate_policy(policy);
    return std::make_shared<pg::PoolState>(std::move(url), std::move(policy));
}
}

struct PostgresPool::Impl {
    explicit Impl(std::shared_ptr<pg::PoolState> pool_state) : state(std::move(pool_state)) {}
    std::shared_ptr<pg::PoolState> state;
    pg::ConnectorThreads connectors;
};

PostgresPool::PostgresPool(std::string url, PostgresPolicy policy)
    : impl_(std::make_unique<Impl>(make_state(std::move(url), std::move(policy)))) {}

PostgresPool::~PostgresPool() {
    impl_->state->close();
    // Each attempt ends by its connect deadline, except a host name lookup that libpq performs synchronously.
    impl_->connectors.join_all();
}

std::unique_ptr<DbConnection> PostgresPool::acquire(DbDeadline deadline) {
    const auto& policy = impl_->state->policy;
    deadline = std::min(deadline, Clock::now() + policy.acquire_timeout);
    pg::require_time(deadline);
    auto lease = std::make_unique<Lease>(impl_->state, deadline);
    if (lease->connected()) return lease;

    // libpq may resolve DNS synchronously. The attempt keeps its slot until it ends, even after the
    // caller's deadline has passed; a connection finished late goes back to the idle list.
    const auto connect_deadline = std::min(deadline, Clock::now() + policy.connect_timeout);
    auto connect = std::make_shared<std::packaged_task<std::unique_ptr<Lease>()>>(
        [lease = std::move(lease), connect_deadline]() mutable {
            lease->connect(connect_deadline);
            return std::move(lease);
        });
    auto result = connect->get_future();
    try {
        impl_->connectors.start([connect] { (*connect)(); });
    } catch (const std::system_error&) {
        // No thread could be created. The attempt never ran; its lease returns the slot as acquire unwinds.
        throw DbDisconnected("PostgreSQL connection thread unavailable");
    }
    if (result.wait_until(connect_deadline) != std::future_status::ready)
        throw DbTimeout("PostgreSQL connect deadline expired");
    pg::require_time(connect_deadline);
    return result.get();
}

bool PostgresPool::close(DbDeadline deadline) {
    impl_->state->close();
    if (!impl_->state->wait_drained(deadline)) return false;
    // Every attempt has returned its slot, so its thread is only finishing.
    impl_->connectors.join_all();
    return true;
}
}
