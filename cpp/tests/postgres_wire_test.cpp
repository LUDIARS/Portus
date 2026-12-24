// Domain: postgres-client
#include "test.hpp"
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>
#include "command_outcome.hpp"
#include "result_copy.hpp"
#include "wire.hpp"

namespace {
using namespace portus;

pg::PgResult make_result(ExecStatusType status) {
    pg::PgResult result(PQmakeEmptyPGresult(nullptr, status), PQclear);
    if (!result) throw std::runtime_error("Could not construct the test result");
    return result;
}

// Give a synthetic result named columns of the given type OIDs.
void set_columns(PGresult& result, std::vector<std::string>& names, Oid type) {
    std::vector<PGresAttDesc> attributes(names.size());
    for (std::size_t index = 0; index < names.size(); ++index) {
        attributes[index].name = names[index].data();
        attributes[index].typid = type;
    }
    if (PQsetResultAttrs(&result, static_cast<int>(attributes.size()), attributes.data()) != 1)
        throw std::runtime_error("Could not describe the test result");
}

// Hands the DbResult created by DbConnection::command to a driver-side callback.
class Synthetic final : public DbConnection {
public:
    explicit Synthetic(std::function<void(DbResult&)> fill) : fill_(std::move(fill)) {}
    void begin(DbDeadline) override {}
    void commit(DbDeadline) override {}
    void rollback(DbDeadline) override {}
private:
    void execute(const DbQuery&, DbDeadline, DbResult& result) override { fill_(result); }
    std::function<void(DbResult&)> fill_;
};

DbCommandResult run_driver(std::function<void(DbResult&)> fill) {
    Synthetic connection(std::move(fill));
    return connection.command({"SELECT 1", {}, 4}, DbDeadline::max());
}

// Same, through DbConnection::query, the rows-only path of existing callers such as Actio.
std::vector<DbRow> run_query(std::function<void(DbResult&)> fill) {
    Synthetic connection(std::move(fill));
    return connection.query({"SELECT 1", {}, 4}, DbDeadline::max());
}

template<class Exception>
bool raises(const pg::CommandOutcome& outcome) {
    try {
        outcome.raise();
    } catch (const Exception&) {
        return true;
    }
    return false;
}

TEST(pg_row, "Copy NULL, empty and non-empty fields of a single-row result") {
    const auto result = run_driver([](DbResult& destination) {
        auto row = make_result(PGRES_SINGLE_TUPLE);
        std::array<PGresAttDesc, 3> attributes{};
        std::array<char, 2> value{'a', 'b'};
        if (PQsetResultAttrs(row.get(), static_cast<int>(attributes.size()), attributes.data()) != 1
            || PQsetvalue(row.get(), 0, 0, nullptr, -1) != 1
            || PQsetvalue(row.get(), 0, 1, value.data(), 0) != 1
            || PQsetvalue(row.get(), 0, 2, value.data(), static_cast<int>(value.size())) != 1)
            throw std::runtime_error("Could not construct the test row");
        pg::append_row(*row, destination);
    });
    const DbRow expected{std::nullopt, std::string{}, std::string("ab")};
    CHECK_EQ(result.rows.size(), 1u);
    CHECK(result.rows.front() == expected);
}

TEST(pg_row_limits, "Refuse fields and column counts above the Portus limits") {
    CHECK_THROWS(run_driver([](DbResult& destination) {
        auto row = make_result(PGRES_SINGLE_TUPLE);
        std::array<PGresAttDesc, 1> attributes{};
        std::string oversized(db_max_value_bytes + 1, 'x');
        if (PQsetResultAttrs(row.get(), 1, attributes.data()) != 1
            || PQsetvalue(row.get(), 0, 0, oversized.data(), static_cast<int>(oversized.size())) != 1)
            throw std::runtime_error("unexpected setup failure");
        pg::append_row(*row, destination);
    }));
    CHECK_THROWS(run_driver([](DbResult& destination) {
        auto row = make_result(PGRES_SINGLE_TUPLE);
        std::vector<PGresAttDesc> attributes(db_max_columns + 1);
        if (PQsetResultAttrs(row.get(), static_cast<int>(attributes.size()), attributes.data()) != 1)
            throw std::runtime_error("unexpected setup failure");
        pg::append_row(*row, destination);
    }));
}

TEST(pg_describe, "Copy column names and type OIDs from the final result of a command") {
    const auto result = run_driver([](DbResult& destination) {
        std::vector<std::string> names{"id", "body"};
        auto described = make_result(PGRES_TUPLES_OK);
        set_columns(*described, names, 20);
        pg::describe_columns(*described, destination);
    });
    CHECK_EQ(result.columns.size(), 2u);
    CHECK_EQ(result.columns.at(0).name, "id");
    CHECK_EQ(result.columns.at(1).name, "body");
    CHECK_EQ(result.columns.at(0).type_oid, 20u);
    CHECK_THROWS(run_driver([](DbResult& destination) {
        std::vector<std::string> names{std::string(db_max_column_name_bytes + 1, 'n')};
        auto described = make_result(PGRES_TUPLES_OK);
        set_columns(*described, names, 25);
        pg::describe_columns(*described, destination);
    }));
}

TEST(pg_outcome_rows, "Drain single rows, then describe and count from the final result") {
    const auto result = run_driver([](DbResult& destination) {
        pg::CommandOutcome outcome(&destination, {});
        std::vector<std::string> names{"id"};
        auto row = make_result(PGRES_SINGLE_TUPLE);
        set_columns(*row, names, 20);
        std::array<char, 1> value{'7'};
        if (PQsetvalue(row.get(), 0, 0, value.data(), 1) != 1) throw std::runtime_error("unexpected setup failure");
        outcome.observe(*row);
        CHECK(!outcome.settled());
        auto done = make_result(PGRES_TUPLES_OK);
        set_columns(*done, names, 20);
        outcome.observe(*done);
        CHECK(outcome.settled());
        outcome.raise();
        // A row after the final result is a protocol surprise.
        CHECK_THROWS(outcome.observe(*row));
    });
    CHECK_EQ(result.rows.size(), 1u);
    CHECK_EQ(result.rows.at(0).at(0).value(), "7");
    CHECK_EQ(result.columns.size(), 1u);
    CHECK_EQ(result.columns.at(0).type_oid, 20u);
    CHECK_EQ(result.affected_rows, std::uint64_t{0});
}

TEST(pg_outcome_query_rows_only, "Describe columns only for command so query keeps Actio's per-row checks") {
    // A final result with no rows and more columns than Portus returns.
    const auto drain_wide_empty_result = [](DbResult& destination) {
        pg::CommandOutcome outcome(&destination, {});
        std::vector<std::string> names(db_max_columns + 1, "c");
        auto done = make_result(PGRES_TUPLES_OK);
        set_columns(*done, names, 25);
        outcome.observe(*done);
        outcome.raise();
    };
    CHECK(run_query(drain_wide_empty_result).empty());
    bool limited = false;
    try { run_driver(drain_wide_empty_result); }
    catch (const std::length_error&) { limited = true; }
    CHECK(limited);
}

TEST(pg_outcome_errors, "Map completed errors by SQLSTATE without keeping server text") {
    {
        pg::CommandOutcome outcome(nullptr, {});
        CHECK_THROWS(outcome.observe_error(nullptr));
    }
    {
        pg::CommandOutcome outcome(nullptr, {});
        outcome.observe_error("57014");
        CHECK(raises<DbTimeout>(outcome));
    }
    {
        pg::CommandOutcome outcome(nullptr, {});
        outcome.observe_error("23505");
        bool unique = false;
        try { outcome.raise(); }
        catch (const DbRejected& rejected) { unique = rejected.sqlstate() == "23505"; }
        CHECK(unique);
        // One command settles once.
        CHECK_THROWS(outcome.observe_error("23505"));
    }
    for (const char* malformed : {"2350", "235050", "2350a", ""}) {
        pg::CommandOutcome outcome(nullptr, {});
        outcome.observe_error(malformed);
        bool empty = false;
        try { outcome.raise(); }
        catch (const DbRejected& rejected) { empty = rejected.sqlstate().empty(); }
        CHECK(empty);
    }
    {
        // libpq's own failure result has no SQLSTATE: the response is lost.
        pg::CommandOutcome outcome(nullptr, {});
        auto failure = make_result(PGRES_FATAL_ERROR);
        bool lost = false;
        try { outcome.observe(*failure); }
        catch (const DbDisconnected&) { lost = true; }
        CHECK(lost);
    }
}

TEST(pg_outcome_unexpected, "Treat undrainable responses as lost and unfinished commands as incomplete") {
    {
        pg::CommandOutcome outcome(nullptr, "BEGIN");
        auto row = make_result(PGRES_SINGLE_TUPLE);
        bool lost = false;
        try { outcome.observe(*row); }
        catch (const DbDisconnected&) { lost = true; }
        CHECK(lost);
    }
    {
        pg::CommandOutcome outcome(nullptr, {});
        auto copy = make_result(PGRES_COPY_IN);
        bool lost = false;
        try { outcome.observe(*copy); }
        catch (const DbDisconnected&) { lost = true; }
        CHECK(lost);
    }
    {
        pg::CommandOutcome outcome(nullptr, {});
        CHECK(raises<DbDisconnected>(outcome));
    }
    {
        // COMMIT answered with another tag (ROLLBACK after an aborted transaction) is not a commit.
        pg::CommandOutcome outcome(nullptr, "COMMIT");
        auto done = make_result(PGRES_COMMAND_OK);
        outcome.observe(*done);
        bool rejected = false;
        try { outcome.raise(); }
        catch (const DbRejected& error) { rejected = error.sqlstate().empty(); }
        CHECK(rejected);
    }
}

TEST(pg_affected_rows, "Read the command-tag count as an unsigned 64-bit decimal") {
    CHECK_EQ(pg::parse_affected_rows(""), std::uint64_t{0});
    CHECK_EQ(pg::parse_affected_rows("0"), std::uint64_t{0});
    CHECK_EQ(pg::parse_affected_rows("42"), std::uint64_t{42});
    CHECK_EQ(pg::parse_affected_rows("18446744073709551615"), (std::numeric_limits<std::uint64_t>::max)());
    CHECK_THROWS(pg::parse_affected_rows(nullptr));
    CHECK_THROWS(pg::parse_affected_rows("18446744073709551616"));
    CHECK_THROWS(pg::parse_affected_rows("123456789012345678901"));
    CHECK_THROWS(pg::parse_affected_rows("-1"));
    CHECK_THROWS(pg::parse_affected_rows(" 1"));
    CHECK_THROWS(pg::parse_affected_rows("4x"));
}
}
