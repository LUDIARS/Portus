// Domain: postgres-client
#pragma once
// PostgreSQL implementation of the portus/db.hpp contract (target portus::postgres, built only with libpq).
// The header stays free of libpq so consumers do not need its include path.
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include "portus/db.hpp"

namespace portus {

inline constexpr std::size_t postgres_max_url_bytes = 16 * 1024;
inline constexpr std::size_t postgres_max_capacity = 256;
inline constexpr std::size_t postgres_max_application_name_bytes = 63;
inline constexpr std::chrono::milliseconds postgres_max_timeout = std::chrono::hours(24);

// Limits chosen by the service. Portus reads no environment variables for them.
// The first five members keep the order of Actio's former policy so its values initialize unchanged.
struct PostgresPolicy {
    std::size_t capacity;                         // physical sessions, including ones still connecting
    std::chrono::milliseconds acquire_timeout;    // pool wait plus connection setup for one acquire
    std::chrono::milliseconds statement_timeout;  // server statement_timeout and the client cap per command
    std::chrono::seconds keepalive_idle;          // TCP keepalive idle time; zero turns keepalives off
    std::chrono::milliseconds idle_timeout;       // idle sessions older than this are closed, not reused
    std::chrono::milliseconds connect_timeout;    // one physical connection setup, within acquire_timeout
    std::string application_name;                 // printable ASCII; empty leaves libpq's default
};

// Lazy pool of exclusive PostgreSQL sessions shared by worker threads.
class PostgresPool final : public DbPool {
public:
    // Throw std::invalid_argument for a URL other than a bounded postgres:// or postgresql:// URI,
    // or for a policy limit out of range. No connection is opened until acquire.
    PostgresPool(std::string url, PostgresPolicy policy);
    // Refuse new leases and join connection attempts still running. Leases may outlive the pool.
    ~PostgresPool() override;
    PostgresPool(const PostgresPool&) = delete;
    PostgresPool& operator=(const PostgresPool&) = delete;

    // Return an exclusive session within min(deadline, now + acquire_timeout).
    // After close: std::logic_error. Leases expose DbConnection::command for metadata and counts.
    std::unique_ptr<DbConnection> acquire(DbDeadline deadline) override;
    // Refuse new leases, close idle sessions, and wait until leased sessions and connection attempts return.
    // True when everything returned before deadline. May be called again to keep waiting.
    bool close(DbDeadline deadline);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
