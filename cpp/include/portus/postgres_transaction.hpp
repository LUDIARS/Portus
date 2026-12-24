// Domain: postgres-client
#pragma once
// Transaction helpers over one DbConnection lease, using PostgreSQL's SAVEPOINT and pg_advisory_xact_lock.
// Part of portus::postgres. The SQL goes through DbConnection only, so fakes can stand in for libpq in tests.
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include "portus/db.hpp"

namespace portus {

inline constexpr std::size_t postgres_max_savepoint_prefix_bytes = 40;

// Two-key form of pg_advisory_xact_lock(int4, int4), held until COMMIT or ROLLBACK.
struct PostgresAdvisoryLock {
    std::int32_t key1;
    std::int32_t key2;
};

// Savepoint prefixes must match [a-z_][a-z0-9_]* and fit postgres_max_savepoint_prefix_bytes.
struct PostgresTransactionOptions {
    std::optional<PostgresAdvisoryLock> advisory_lock;
    std::string statement_savepoint_prefix = "portus_statement_";
    std::string nested_savepoint_prefix = "portus_nested_";
};

class PostgresTransaction;
namespace detail {
// BEGIN, optional advisory lock, work, COMMIT. Any failure rolls back and rethrows the original exception.
void run_postgres_transaction(DbConnection& connection, DbDeadline deadline,
                              const PostgresTransactionOptions& options,
                              const std::function<void(PostgresTransaction&)>& work);

// The work's value after a run that returns only once the work has run (it throws otherwise). An empty
// result means that promise was broken, so it is reported instead of being read.
template<class Result>
Result take_work_result(std::optional<Result>& result) {
    if (!result) throw std::logic_error("postgres transaction returned without running its work");
    return std::move(*result);
}
}

// One top-level transaction on one lease. Savepoint names share one counter starting at 0.
class PostgresTransaction {
public:
    PostgresTransaction(const PostgresTransaction&) = delete;
    PostgresTransaction& operator=(const PostgresTransaction&) = delete;

    // The leased connection, for statements that need no savepoint.
    DbConnection& connection() const noexcept { return connection_; }
    // The deadline shared by every command of the transaction.
    DbDeadline deadline() const noexcept { return deadline_; }

    // Run query inside SAVEPOINT <statement prefix><n>, then RELEASE it. When the query fails, ROLLBACK TO
    // and RELEASE the savepoint before rethrowing, so a caught DbRejected (for example SQLSTATE 23505)
    // leaves the transaction usable. If the savepoint cannot be restored, the original failure is still
    // rethrown, but every later statement, nested block and the COMMIT rethrow the restore failure.
    DbCommandResult statement(const DbQuery& query);

    // Run work(*this) inside SAVEPOINT <nested prefix><n>. When work throws, ROLLBACK TO and RELEASE the
    // savepoint and rethrow work's exception unchanged.
    template<class Work>
    auto nested(Work&& work) {
        using Result = std::invoke_result_t<Work&, PostgresTransaction&>;
        if constexpr (std::is_void_v<Result>) {
            run_nested([&](PostgresTransaction& transaction) { work(transaction); });
        } else {
            std::optional<Result> result;
            run_nested([&](PostgresTransaction& transaction) { result.emplace(work(transaction)); });
            return detail::take_work_result(result);
        }
    }

    // False after a savepoint could not be restored or a savepoint command failed.
    bool usable() const noexcept { return !broken_; }

private:
    friend void detail::run_postgres_transaction(DbConnection&, DbDeadline, const PostgresTransactionOptions&,
                                                 const std::function<void(PostgresTransaction&)>&);
    PostgresTransaction(DbConnection& connection, DbDeadline deadline, PostgresTransactionOptions options);

    void begin();
    void commit();
    void rollback_quietly() noexcept;
    void run_nested(const std::function<void(PostgresTransaction&)>& work);
    void require_usable() const;
    std::string open_savepoint(const std::string& prefix);
    void release_savepoint(const std::string& name);
    void restore_savepoint(const std::string& name) noexcept;
    void control(const std::string& sql);

    DbConnection& connection_;
    const DbDeadline deadline_;
    const PostgresTransactionOptions options_;
    std::uint64_t next_savepoint_ = 0;
    std::exception_ptr broken_;
    bool opened_ = false;  // BEGIN may have reached the server, so a failure must roll back
};

// Run work(PostgresTransaction&) between BEGIN and COMMIT on one leased connection, taking the advisory lock
// right after BEGIN when options request one. An exception from any step rolls back and is rethrown unchanged.
// Throws std::invalid_argument for invalid savepoint prefixes before sending any SQL. When the connection
// refuses BEGIN with std::logic_error (it is already inside a transaction), nothing is rolled back, so an
// outer transaction on the same lease is left intact. Nest with PostgresTransaction::nested instead.
template<class Work>
auto run_postgres_transaction(DbConnection& connection, DbDeadline deadline,
                              const PostgresTransactionOptions& options, Work&& work) {
    using Result = std::invoke_result_t<Work&, PostgresTransaction&>;
    if constexpr (std::is_void_v<Result>) {
        detail::run_postgres_transaction(connection, deadline, options,
                                         [&](PostgresTransaction& transaction) { work(transaction); });
    } else {
        std::optional<Result> result;
        detail::run_postgres_transaction(connection, deadline, options,
                                         [&](PostgresTransaction& transaction) { result.emplace(work(transaction)); });
        return detail::take_work_result(result);
    }
}

// Acquire one lease from pool, run the transaction on it, and return the lease to the pool.
template<class Work>
auto run_postgres_transaction(DbPool& pool, DbDeadline deadline,
                              const PostgresTransactionOptions& options, Work&& work) {
    const std::unique_ptr<DbConnection> lease = pool.acquire(deadline);
    return run_postgres_transaction(*lease, deadline, options, std::forward<Work>(work));
}
}
