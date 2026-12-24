// Domain: postgres-client
#include "test.hpp"
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include "portus/postgres_transaction.hpp"

namespace {
using namespace portus;
using Log = std::vector<std::string>;

struct Business : std::runtime_error {
    Business() : std::runtime_error("business rule") {}
};

// Records every command in order and throws the failure registered for its exact text.
// Like PostgresConnection, BEGIN inside an open transaction is refused before anything is sent.
class Recorder final : public DbConnection {
public:
    explicit Recorder(Log& log) : log_(log) {}
    std::map<std::string, std::function<void()>> failures;
    void begin(DbDeadline) override {
        if (in_transaction_) throw std::logic_error("PostgreSQL transaction already active");
        record("BEGIN");
        in_transaction_ = true;
    }
    void commit(DbDeadline) override {
        record("COMMIT");
        in_transaction_ = false;
    }
    void rollback(DbDeadline) override {
        record("ROLLBACK");
        in_transaction_ = false;
    }
private:
    void record(const std::string& sql) {
        log_.push_back(sql);
        const auto failure = failures.find(sql);
        if (failure != failures.end()) failure->second();
    }
    void execute(const DbQuery& query, DbDeadline, DbResult& result) override {
        record(std::string(query.sql));
        if (query.max_rows > 0) result.append({"1"});
        result.set_affected_rows(1);
    }
    Log& log_;
    bool in_transaction_ = false;
};

PostgresTransactionOptions aedilis_options() {
    PostgresTransactionOptions options;
    options.advisory_lock = PostgresAdvisoryLock{17502, 2};
    options.statement_savepoint_prefix = "aedilis_statement_";
    options.nested_savepoint_prefix = "aedilis_nested_";
    return options;
}

std::function<void()> reject(const char* sqlstate) {
    return [sqlstate] { throw DbRejected("PostgreSQL statement rejected", sqlstate); };
}

std::function<void()> disconnect() {
    return [] { throw DbDisconnected("PostgreSQL lease invalidated"); };
}

TEST(pg_tx_order, "Lock after BEGIN, wrap each statement in a savepoint and commit last") {
    Log log;
    Recorder connection(log);
    const auto inserted = run_postgres_transaction(connection, DbDeadline::max(), aedilis_options(),
        [](PostgresTransaction& transaction) {
            return transaction.statement({"INSERT INTO fixture VALUES ($1)", {"first"}, 0}).affected_rows;
        });
    CHECK_EQ(inserted, std::uint64_t{1});
    const Log expected{"BEGIN", "SELECT pg_advisory_xact_lock(17502, 2)", "SAVEPOINT aedilis_statement_0",
                       "INSERT INTO fixture VALUES ($1)", "RELEASE SAVEPOINT aedilis_statement_0", "COMMIT"};
    CHECK(log == expected);
}

TEST(pg_tx_duplicate, "Continue after a rejected statement and share one savepoint counter") {
    Log log;
    Recorder connection(log);
    connection.failures["INSERT INTO attendance VALUES ($1)"] = reject("23505");
    run_postgres_transaction(connection, DbDeadline::max(), aedilis_options(), [](PostgresTransaction& transaction) {
        bool duplicate = false;
        try { transaction.statement({"INSERT INTO attendance VALUES ($1)", {"nonce"}, 0}); }
        catch (const DbRejected& rejected) { duplicate = rejected.sqlstate() == "23505"; }
        CHECK(duplicate);
        CHECK(transaction.usable());
        CHECK_EQ(transaction.statement({"SELECT 1", {}, 1}).rows.size(), 1u);
        const int nested = transaction.nested([](PostgresTransaction& inner) {
            inner.statement({"UPDATE t SET a = 1", {}, 0});
            return 7;
        });
        CHECK_EQ(nested, 7);
    });
    const Log expected{"BEGIN", "SELECT pg_advisory_xact_lock(17502, 2)",
                       "SAVEPOINT aedilis_statement_0", "INSERT INTO attendance VALUES ($1)",
                       "ROLLBACK TO SAVEPOINT aedilis_statement_0", "RELEASE SAVEPOINT aedilis_statement_0",
                       "SAVEPOINT aedilis_statement_1", "SELECT 1", "RELEASE SAVEPOINT aedilis_statement_1",
                       "SAVEPOINT aedilis_nested_2", "SAVEPOINT aedilis_statement_3", "UPDATE t SET a = 1",
                       "RELEASE SAVEPOINT aedilis_statement_3", "RELEASE SAVEPOINT aedilis_nested_2", "COMMIT"};
    CHECK(log == expected);
}

TEST(pg_tx_work_failure, "Roll back and rethrow the work's own exception without committing") {
    Log log;
    Recorder connection(log);
    bool business = false;
    try {
        run_postgres_transaction(connection, DbDeadline::max(), PostgresTransactionOptions{},
            [](PostgresTransaction& transaction) {
                transaction.statement({"DELETE FROM t", {}, 0});
                throw Business();
            });
    } catch (const Business&) {
        business = true;
    }
    CHECK(business);
    const Log expected{"BEGIN", "SAVEPOINT portus_statement_0", "DELETE FROM t",
                       "RELEASE SAVEPOINT portus_statement_0", "ROLLBACK"};
    CHECK(log == expected);
}

TEST(pg_tx_nested_failure, "Undo only the nested block and rethrow its exception unchanged") {
    Log log;
    Recorder connection(log);
    run_postgres_transaction(connection, DbDeadline::max(), PostgresTransactionOptions{},
        [](PostgresTransaction& transaction) {
            bool business = false;
            try {
                transaction.nested([](PostgresTransaction& inner) {
                    inner.statement({"INSERT INTO t VALUES (1)", {}, 0});
                    throw Business();
                });
            } catch (const Business&) {
                business = true;
            }
            CHECK(business);
            CHECK(transaction.usable());
        });
    const Log expected{"BEGIN", "SAVEPOINT portus_nested_0", "SAVEPOINT portus_statement_1",
                       "INSERT INTO t VALUES (1)", "RELEASE SAVEPOINT portus_statement_1",
                       "ROLLBACK TO SAVEPOINT portus_nested_0", "RELEASE SAVEPOINT portus_nested_0", "COMMIT"};
    CHECK(log == expected);
}

TEST(pg_tx_broken, "Refuse further statements and the commit after a savepoint cannot be restored") {
    Log log;
    Recorder connection(log);
    connection.failures["INSERT INTO t VALUES (1)"] = reject("23505");
    connection.failures["ROLLBACK TO SAVEPOINT portus_statement_0"] = disconnect();
    bool disconnected = false;
    try {
        run_postgres_transaction(connection, DbDeadline::max(), PostgresTransactionOptions{},
            [](PostgresTransaction& transaction) {
                bool original = false;
                try { transaction.statement({"INSERT INTO t VALUES (1)", {}, 0}); }
                catch (const DbRejected&) { original = true; }
                CHECK(original);
                CHECK(!transaction.usable());
                // Tolerating the duplicate must not lead to a commit of the broken transaction.
            });
    } catch (const DbDisconnected&) {
        disconnected = true;
    }
    CHECK(disconnected);
    const Log expected{"BEGIN", "SAVEPOINT portus_statement_0", "INSERT INTO t VALUES (1)",
                       "ROLLBACK TO SAVEPOINT portus_statement_0", "ROLLBACK"};
    CHECK(log == expected);
}

TEST(pg_tx_control_failures, "Roll back when BEGIN or COMMIT fails and keep the SQLSTATE of COMMIT") {
    Log begin_log;
    Recorder begin_failure(begin_log);
    begin_failure.failures["BEGIN"] = disconnect();
    CHECK_THROWS(run_postgres_transaction(begin_failure, DbDeadline::max(), PostgresTransactionOptions{},
                                          [](PostgresTransaction&) {}));
    CHECK(begin_log == (Log{"BEGIN", "ROLLBACK"}));

    Log commit_log;
    Recorder commit_failure(commit_log);
    // Deferred foreign keys fail at COMMIT.
    commit_failure.failures["COMMIT"] = reject("23503");
    bool foreign_key = false;
    try {
        run_postgres_transaction(commit_failure, DbDeadline::max(), PostgresTransactionOptions{},
                                 [](PostgresTransaction&) {});
    } catch (const DbRejected& rejected) {
        foreign_key = rejected.sqlstate() == "23503";
    }
    CHECK(foreign_key);
    CHECK(commit_log == (Log{"BEGIN", "COMMIT", "ROLLBACK"}));
}

TEST(pg_tx_rollback_failure, "Ignore a failing ROLLBACK and rethrow the work's original exception") {
    Log log;
    Recorder connection(log);
    connection.failures["ROLLBACK"] = disconnect();
    bool business = false;
    try {
        run_postgres_transaction(connection, DbDeadline::max(), PostgresTransactionOptions{},
                                 [](PostgresTransaction&) { throw Business(); });
    } catch (const Business&) {
        business = true;
    }
    CHECK(business);
    CHECK(log == (Log{"BEGIN", "ROLLBACK"}));
}

TEST(pg_tx_release_failure, "Refuse later statements and the commit after RELEASE SAVEPOINT fails") {
    Log log;
    Recorder connection(log);
    connection.failures["RELEASE SAVEPOINT portus_statement_0"] = disconnect();
    bool disconnected = false;
    try {
        run_postgres_transaction(connection, DbDeadline::max(), PostgresTransactionOptions{},
            [](PostgresTransaction& transaction) {
                bool lost = false;
                try { transaction.statement({"UPDATE t SET a = 1", {}, 0}); }
                catch (const DbDisconnected&) { lost = true; }
                CHECK(lost);
                CHECK(!transaction.usable());
                // The release failure is rethrown without sending another savepoint.
                CHECK_THROWS(transaction.statement({"SELECT 1", {}, 1}));
            });
    } catch (const DbDisconnected&) {
        disconnected = true;
    }
    CHECK(disconnected);
    const Log expected{"BEGIN", "SAVEPOINT portus_statement_0", "UPDATE t SET a = 1",
                       "RELEASE SAVEPOINT portus_statement_0", "ROLLBACK"};
    CHECK(log == expected);
}

TEST(pg_tx_nested_restore_failure, "Rethrow the nested exception but refuse the commit when its savepoint is lost") {
    Log log;
    Recorder connection(log);
    connection.failures["ROLLBACK TO SAVEPOINT portus_nested_0"] = disconnect();
    bool disconnected = false;
    try {
        run_postgres_transaction(connection, DbDeadline::max(), PostgresTransactionOptions{},
            [](PostgresTransaction& transaction) {
                bool business = false;
                try { transaction.nested([](PostgresTransaction&) { throw Business(); }); }
                catch (const Business&) { business = true; }
                CHECK(business);
                CHECK(!transaction.usable());
            });
    } catch (const DbDisconnected&) {
        disconnected = true;
    }
    CHECK(disconnected);
    const Log expected{"BEGIN", "SAVEPOINT portus_nested_0", "ROLLBACK TO SAVEPOINT portus_nested_0", "ROLLBACK"};
    CHECK(log == expected);
}

TEST(pg_tx_begin_refused, "Leave the outer transaction alone when a second BEGIN on the lease is refused") {
    Log log;
    Recorder connection(log);
    run_postgres_transaction(connection, DbDeadline::max(), PostgresTransactionOptions{},
        [](PostgresTransaction& outer) {
            outer.statement({"INSERT INTO t VALUES (1)", {}, 0});
            bool refused = false;
            try {
                // Nesting belongs to outer.nested; a second top-level transaction on the lease is refused.
                run_postgres_transaction(outer.connection(), outer.deadline(), PostgresTransactionOptions{},
                                         [](PostgresTransaction&) {});
            } catch (const std::logic_error&) {
                refused = true;
            }
            CHECK(refused);
            CHECK(outer.usable());
        });
    // No ROLLBACK between the refusal and the outer COMMIT.
    const Log expected{"BEGIN", "SAVEPOINT portus_statement_0", "INSERT INTO t VALUES (1)",
                       "RELEASE SAVEPOINT portus_statement_0", "COMMIT"};
    CHECK(log == expected);
}

TEST(pg_tx_options, "Validate savepoint prefixes before any SQL and format negative lock keys") {
    for (const char* prefix : {"", "1abc", "Bad", "a;DROP TABLE t", "a b"}) {
        Log log;
        Recorder connection(log);
        PostgresTransactionOptions options;
        options.statement_savepoint_prefix = prefix;
        bool invalid = false;
        try { run_postgres_transaction(connection, DbDeadline::max(), options, [](PostgresTransaction&) {}); }
        catch (const std::invalid_argument&) { invalid = true; }
        CHECK(invalid);
        CHECK(log.empty());
    }
    Log log;
    Recorder connection(log);
    PostgresTransactionOptions options;
    options.nested_savepoint_prefix = std::string(postgres_max_savepoint_prefix_bytes + 1, 'a');
    CHECK_THROWS(run_postgres_transaction(connection, DbDeadline::max(), options, [](PostgresTransaction&) {}));
    options.nested_savepoint_prefix = std::string(postgres_max_savepoint_prefix_bytes, 'a');
    options.advisory_lock = PostgresAdvisoryLock{-1, 2147483647};
    run_postgres_transaction(connection, DbDeadline::max(), options, [](PostgresTransaction&) {});
    CHECK(log == (Log{"BEGIN", "SELECT pg_advisory_xact_lock(-1, 2147483647)", "COMMIT"}));
}

// Leases share one log so the test sees the order across acquire and release.
class RecordingPool final : public DbPool {
public:
    explicit RecordingPool(Log& log) : log_(log) {}
    std::unique_ptr<DbConnection> acquire(DbDeadline) override {
        log_.push_back("acquire");
        return std::make_unique<Recorder>(log_);
    }
private:
    Log& log_;
};

TEST(pg_tx_pool, "Run the whole transaction on one lease acquired from the pool") {
    Log log;
    RecordingPool pool(log);
    const auto rows = run_postgres_transaction(pool, DbDeadline::max(), aedilis_options(),
        [](PostgresTransaction& transaction) { return transaction.statement({"SELECT 1", {}, 1}).rows.size(); });
    CHECK_EQ(rows, 1u);
    const Log expected{"acquire", "BEGIN", "SELECT pg_advisory_xact_lock(17502, 2)",
                       "SAVEPOINT aedilis_statement_0", "SELECT 1", "RELEASE SAVEPOINT aedilis_statement_0",
                       "COMMIT"};
    CHECK(log == expected);
}
}
