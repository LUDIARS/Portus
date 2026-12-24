// Domain: postgres-client
// Tests against a real PostgreSQL server. CTest registers them only with -DPORTUS_POSTGRES_LIVE_TESTS=ON,
// and they fail (never skip) when PORTUS_POSTGRES_TEST_URL is not set. They use temporary tables only.
#include "test.hpp"
#include <memory>
#include <string>
#include <thread>
#include "portus/env.hpp"
#include "portus/postgres.hpp"
#include "portus/postgres_transaction.hpp"

namespace {
using namespace portus;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

PostgresPolicy live_policy() { return {2, 5000ms, 2000ms, 15s, 30000ms, 5000ms, "portus_live_test"}; }

DbDeadline soon() { return Clock::now() + 10s; }

std::unique_ptr<PostgresPool> open_pool() {
    const std::string url = get_env("PORTUS_POSTGRES_TEST_URL");
    if (url.empty()) throw std::runtime_error("PORTUS_POSTGRES_TEST_URL is not set");
    return std::make_unique<PostgresPool>(url, live_policy());
}

// Temporary tables belong to the session, so every statement of a test uses one lease.
void create_items(DbConnection& lease) {
    lease.command({"CREATE TEMP TABLE portus_live_items (id int8 PRIMARY KEY, body text NOT NULL)", {}, 0}, soon());
}

TEST(livepg_metadata, "Return column names, type OIDs, affected rows and the session settings") {
    const auto pool = open_pool();
    const auto lease = pool->acquire(soon());
    create_items(*lease);
    const auto inserted = lease->command({"INSERT INTO portus_live_items VALUES (1, 'a'), (2, 'b')", {}, 0}, soon());
    CHECK_EQ(inserted.affected_rows, std::uint64_t{2});
    CHECK(inserted.columns.empty());
    const auto selected = lease->command({"SELECT id, body FROM portus_live_items ORDER BY id", {}, 2}, soon());
    CHECK_EQ(selected.columns.size(), 2u);
    CHECK_EQ(selected.columns.at(0).name, "id");
    CHECK_EQ(selected.columns.at(0).type_oid, 20u);
    CHECK_EQ(selected.columns.at(1).name, "body");
    CHECK_EQ(selected.columns.at(1).type_oid, 25u);
    CHECK_EQ(selected.rows.size(), 2u);
    CHECK_EQ(selected.affected_rows, std::uint64_t{2});
    const auto updated = lease->command({"UPDATE portus_live_items SET body = $1 WHERE id = $2", {"c", "2"}, 0}, soon());
    CHECK_EQ(updated.affected_rows, std::uint64_t{1});
    const auto name = lease->query({"SHOW application_name", {}, 1}, soon());
    CHECK_EQ(name.at(0).at(0).value(), "portus_live_test");
    const auto timeout = lease->query({"SHOW statement_timeout", {}, 1}, soon());
    CHECK_EQ(timeout.at(0).at(0).value(), "2s");
}

TEST(livepg_sqlstate, "Carry the SQLSTATE without values and keep the session usable") {
    const auto pool = open_pool();
    const auto lease = pool->acquire(soon());
    create_items(*lease);
    lease->command({"INSERT INTO portus_live_items VALUES (1, 'secret-value')", {}, 0}, soon());
    bool unique = false;
    try {
        lease->command({"INSERT INTO portus_live_items VALUES (1, 'secret-value')", {}, 0}, soon());
    } catch (const DbRejected& rejected) {
        unique = rejected.sqlstate() == "23505" && std::string(rejected.what()).find("secret") == std::string::npos;
    }
    CHECK(unique);
    bool not_null = false;
    try {
        lease->command({"INSERT INTO portus_live_items VALUES (2, NULL)", {}, 0}, soon());
    } catch (const DbRejected& rejected) {
        not_null = rejected.sqlstate() == "23502";
    }
    CHECK(not_null);
    CHECK_EQ(lease->query({"SELECT 1", {}, 1}, soon()).size(), 1u);
}

TEST(livepg_savepoint, "Recover a rejected statement inside a locked transaction and commit the rest") {
    const auto pool = open_pool();
    const auto lease = pool->acquire(soon());
    create_items(*lease);
    PostgresTransactionOptions options;
    options.advisory_lock = PostgresAdvisoryLock{17502, 9};
    run_postgres_transaction(*lease, soon(), options, [](PostgresTransaction& transaction) {
        transaction.statement({"INSERT INTO portus_live_items VALUES (1, 'first')", {}, 0});
        bool duplicate = false;
        try { transaction.statement({"INSERT INTO portus_live_items VALUES (1, 'again')", {}, 0}); }
        catch (const DbRejected& rejected) { duplicate = rejected.sqlstate() == "23505"; }
        CHECK(duplicate);
        transaction.statement({"INSERT INTO portus_live_items VALUES (2, 'second')", {}, 0});
    });
    const auto count = lease->query({"SELECT count(*) FROM portus_live_items", {}, 1}, soon());
    CHECK_EQ(count.at(0).at(0).value(), "2");

    // Without a savepoint the transaction is aborted, and COMMIT is refused.
    lease->begin(soon());
    CHECK_THROWS(lease->command({"INSERT INTO portus_live_items VALUES (1, 'again')", {}, 0}, soon()));
    CHECK_THROWS(lease->commit(soon()));
    lease->rollback(soon());
    CHECK_EQ(lease->query({"SELECT count(*) FROM portus_live_items", {}, 1}, soon()).at(0).at(0).value(), "2");
}

TEST(livepg_server_cancel, "Report a server-side statement timeout as DbTimeout and keep the session") {
    const auto pool = open_pool();
    const auto lease = pool->acquire(soon());
    lease->begin(soon());
    // The server cancels long before the 2 s client cap, so the response completes with 57014.
    lease->command({"SET LOCAL statement_timeout = '200ms'", {}, 0}, soon());
    bool canceled = false;
    try { lease->query({"SELECT pg_sleep(1)", {}, 1}, soon()); }
    catch (const DbTimeout&) { canceled = true; }
    CHECK(canceled);
    lease->rollback(soon());
    CHECK_EQ(lease->query({"SELECT 1", {}, 1}, soon()).size(), 1u);
}

TEST(livepg_ended_session, "Replace idle sessions the server has ended instead of handing them out") {
    const auto pool = open_pool();
    {
        const auto first = pool->acquire(soon());
        const auto second = pool->acquire(soon());
        const auto pid = first->query({"SELECT pg_backend_pid()::text", {}, 1}, soon()).at(0).at(0).value();
        const auto other = second->query({"SELECT pg_backend_pid()::text", {}, 1}, soon()).at(0).at(0).value();
        CHECK(pid != other);
    }
    // Both are idle now. End them from a session of another pool.
    const auto admin = open_pool();
    admin->acquire(soon())->query({"SELECT pg_terminate_backend(pid) FROM pg_stat_activity WHERE pid <> pg_backend_pid() "
        "AND application_name = 'portus_live_test'", {}, 8}, soon());
    std::this_thread::sleep_for(200ms);
    for (int round = 0; round < 3; ++round) {
        const auto first = pool->acquire(soon());
        const auto second = pool->acquire(soon());
        CHECK_EQ(first->query({"SELECT 1", {}, 1}, soon()).at(0).at(0).value(), "1");
        CHECK_EQ(second->query({"SELECT 1", {}, 1}, soon()).at(0).at(0).value(), "1");
    }
}

TEST(livepg_close, "Reuse a returned session, drain on close and refuse leases afterwards") {
    const auto pool = open_pool();
    {
        const auto lease = pool->acquire(soon());
        CHECK_EQ(lease->query({"SELECT 1", {}, 1}, soon()).size(), 1u);
    }
    {
        const auto again = pool->acquire(soon());
        CHECK_EQ(again->query({"SELECT 1", {}, 1}, soon()).size(), 1u);
    }
    CHECK(pool->close(soon()));
    CHECK_THROWS(pool->acquire(soon()));
}
}
