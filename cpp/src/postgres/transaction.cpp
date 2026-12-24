// Domain: postgres-client
#include "portus/postgres_transaction.hpp"
#include <stdexcept>
#include <string_view>

namespace portus {
namespace {
// Savepoint names are spliced into SQL, so only a lower-case identifier prefix is accepted.
bool valid_prefix(std::string_view prefix) {
    if (prefix.empty() || prefix.size() > postgres_max_savepoint_prefix_bytes) return false;
    const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; };
    if (!letter(prefix.front())) return false;
    for (const char c : prefix) {
        if (!letter(c) && !(c >= '0' && c <= '9')) return false;
    }
    return true;
}
}

namespace detail {
void run_postgres_transaction(DbConnection& connection, DbDeadline deadline,
                              const PostgresTransactionOptions& options,
                              const std::function<void(PostgresTransaction&)>& work) {
    PostgresTransaction transaction(connection, deadline, options);
    try {
        transaction.begin();
        work(transaction);
        transaction.commit();
    } catch (...) {
        transaction.rollback_quietly();
        throw;
    }
}
}

PostgresTransaction::PostgresTransaction(DbConnection& connection, DbDeadline deadline,
                                         PostgresTransactionOptions options)
    : connection_(connection), deadline_(deadline), options_(std::move(options)) {
    if (!valid_prefix(options_.statement_savepoint_prefix) || !valid_prefix(options_.nested_savepoint_prefix))
        throw std::invalid_argument("PostgreSQL savepoint prefix must match [a-z_][a-z0-9_]* within 40 bytes");
}

void PostgresTransaction::begin() {
    opened_ = true;
    try {
        connection_.begin(deadline_);
    } catch (const std::logic_error&) {
        // Refused before BEGIN was sent, for example on a lease already inside a transaction. That
        // transaction belongs to the caller, so it must not be rolled back here.
        opened_ = false;
        throw;
    }
    if (!options_.advisory_lock) return;
    // The keys are formatted integers, never caller text.
    const auto& lock = *options_.advisory_lock;
    const std::string sql = "SELECT pg_advisory_xact_lock(" + std::to_string(lock.key1) + ", "
        + std::to_string(lock.key2) + ")";
    connection_.query({sql, {}, 1}, deadline_);
}

void PostgresTransaction::commit() {
    require_usable();
    connection_.commit(deadline_);
}

void PostgresTransaction::rollback_quietly() noexcept {
    if (!opened_) return;
    try {
        connection_.rollback(deadline_);
    } catch (...) {
        // Keep the caller's original failure. A session left inside a transaction is discarded by the pool.
    }
}

DbCommandResult PostgresTransaction::statement(const DbQuery& query) {
    const std::string name = open_savepoint(options_.statement_savepoint_prefix);
    DbCommandResult result;
    try {
        result = connection_.command(query, deadline_);
    } catch (...) {
        restore_savepoint(name);
        throw;
    }
    release_savepoint(name);
    return result;
}

void PostgresTransaction::run_nested(const std::function<void(PostgresTransaction&)>& work) {
    const std::string name = open_savepoint(options_.nested_savepoint_prefix);
    try {
        work(*this);
    } catch (...) {
        restore_savepoint(name);
        throw;
    }
    release_savepoint(name);
}

void PostgresTransaction::require_usable() const {
    if (broken_) std::rethrow_exception(broken_);
}

std::string PostgresTransaction::open_savepoint(const std::string& prefix) {
    require_usable();
    std::string name = prefix + std::to_string(next_savepoint_++);
    control("SAVEPOINT " + name);
    return name;
}

void PostgresTransaction::release_savepoint(const std::string& name) {
    require_usable();
    control("RELEASE SAVEPOINT " + name);
}

void PostgresTransaction::restore_savepoint(const std::string& name) noexcept {
    if (broken_) return;
    try {
        const std::string rollback = "ROLLBACK TO SAVEPOINT " + name;
        const std::string release = "RELEASE SAVEPOINT " + name;
        connection_.query({rollback, {}, 0}, deadline_);
        connection_.query({release, {}, 0}, deadline_);
    } catch (...) {
        // The caller rethrows its own failure; every later use of the transaction rethrows this one.
        broken_ = std::current_exception();
    }
}

void PostgresTransaction::control(const std::string& sql) {
    try {
        connection_.query({sql, {}, 0}, deadline_);
    } catch (...) {
        broken_ = std::current_exception();
        throw;
    }
}
}
