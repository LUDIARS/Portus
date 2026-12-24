// Domain: data-paging
#include "test.hpp"
#include <cstdint>
#include <string>
#include <type_traits>
#include "portus/db.hpp"
#include "portus/keyset.hpp"

namespace {
using namespace portus;
class Reader final : public DbConnection {
public:
    unsigned calls = 0;
    std::vector<DbText> fields{"task", std::nullopt, ""};
    bool disconnected = false;
    void begin(DbDeadline) override {}
    void commit(DbDeadline) override {}
    void rollback(DbDeadline) override {}
private:
    void execute(const DbQuery& query, DbDeadline, DbResult& result) override {
        ++calls;
        if (disconnected) throw DbDisconnected("disconnected");
        CHECK_EQ(query.params.at(0).value(), "team");
        result.append(fields);
        result.append(fields);
    }
};

TEST(db_page, "Read one visible row plus lookahead with distinct NULL and empty text") {
    Reader reader;
    auto page = read_keyset_page<DbRow>(1, 500, [&](std::size_t count) {
        return reader.query({"select ...", {"team"}, count}, DbDeadline::max());
    });
    CHECK(page.has_more);
    CHECK_EQ(page.rows.size(), 1u);
    CHECK_EQ(page.rows.at(0).at(0).value(), "task");
    CHECK(!page.rows.at(0).at(1));
    CHECK_EQ(page.rows.at(0).at(2).value(), "");
}

TEST(db_bounds, "Reject invalid input before driver entry and cap returned rows and fields") {
    Reader reader;
    const auto end = DbDeadline::max();
    CHECK_THROWS(reader.query({"", {}, 0}, end));
    CHECK_THROWS(reader.query({"select $1", {std::string_view("x\0y", 3)}, 1}, end));
    CHECK_THROWS(reader.query({"select $1", {"team"}, db_max_rows + 1}, end));
    CHECK_THROWS(reader.query({"select $1", {"team"}, 1}, DbDeadline::min()));
    CHECK_EQ(reader.calls, 0u);
    CHECK_THROWS(reader.query({"select $1", {"team"}, 1}, end));
    reader.fields.resize(db_max_columns + 1);
    CHECK_THROWS(reader.query({"select $1", {"team"}, 2}, end));
    const std::string oversized(db_max_value_bytes + 1, 'x');
    reader.fields = {oversized};
    CHECK_THROWS(reader.query({"select $1", {"team"}, 2}, end));
    const std::string full(db_max_value_bytes, 'x');
    reader.fields.assign(db_max_result_bytes / db_max_value_bytes, full);
    CHECK_THROWS(reader.query({"select $1", {"team"}, 2}, end));
}

TEST(db_disconnect, "Expose driver disconnect as a distinct failure") {
    Reader reader;
    reader.disconnected = true;
    bool caught = false;
    try { reader.query({"select $1", {"team"}, 2}, DbDeadline::max()); }
    catch (const DbDisconnected&) { caught = true; }
    CHECK(caught);
}

// Driver stand-in that reports a row description and a command-tag count.
class Describer final : public DbConnection {
public:
    std::vector<DbColumnView> columns{{"id", 20}, {"body", 25}};
    bool describe_twice = false;
    std::size_t filler_bytes = 0;
    bool metadata_requested = false;
    void begin(DbDeadline) override {}
    void commit(DbDeadline) override {}
    void rollback(DbDeadline) override {}
private:
    void execute(const DbQuery&, DbDeadline, DbResult& result) override {
        metadata_requested = result.wants_metadata();
        for (std::size_t left = filler_bytes; left > 0;) {
            const std::string filler(left < db_max_value_bytes ? left : db_max_value_bytes, 'x');
            result.append({filler});
            left -= filler.size();
        }
        result.append({"1", std::nullopt});
        result.describe(columns);
        if (describe_twice) result.describe(columns);
        result.set_affected_rows(3);
    }
};

TEST(db_command, "Return column names, type identifiers and the affected-row count with the rows") {
    Describer driver;
    const auto result = driver.command({"select id, body from t", {}, 1}, DbDeadline::max());
    CHECK_EQ(result.columns.size(), 2u);
    CHECK_EQ(result.columns.at(0).name, "id");
    CHECK_EQ(result.columns.at(0).type_oid, 20u);
    CHECK_EQ(result.columns.at(1).name, "body");
    CHECK_EQ(result.columns.at(1).type_oid, 25u);
    CHECK_EQ(result.rows.size(), 1u);
    CHECK_EQ(result.rows.at(0).at(0).value(), "1");
    CHECK(!result.rows.at(0).at(1));
    CHECK_EQ(result.affected_rows, std::uint64_t{3});
    CHECK(driver.metadata_requested);
    // query keeps its rows-only result for existing callers and tells the driver to skip the metadata.
    CHECK_EQ(driver.query({"select id, body from t", {}, 1}, DbDeadline::max()).size(), 1u);
    CHECK(!driver.metadata_requested);
}

TEST(db_command_bounds, "Bound row descriptions and share the result byte budget with values") {
    Describer driver;
    const auto end = DbDeadline::max();
    CHECK_THROWS(driver.command({"", {}, 1}, end));
    CHECK_THROWS(driver.command({"select 1", {}, 1}, DbDeadline::min()));
    driver.describe_twice = true;
    CHECK_THROWS(driver.command({"select 1", {}, 1}, end));
    driver.describe_twice = false;
    driver.columns.assign(db_max_columns + 1, DbColumnView{"c", 25});
    CHECK_THROWS(driver.command({"select 1", {}, 1}, end));
    const std::string long_name(db_max_column_name_bytes + 1, 'n');
    driver.columns = {DbColumnView{long_name, 25}};
    CHECK_THROWS(driver.command({"select 1", {}, 1}, end));
    const std::string longest_name(db_max_column_name_bytes, 'n');
    driver.columns = {DbColumnView{longest_name, 25}};
    CHECK_EQ(driver.command({"select 1", {}, 1}, end).columns.at(0).name.size(), db_max_column_name_bytes);
    // Values leave 7 bytes of the shared budget: the short names fit, the longest one does not.
    driver.filler_bytes = db_max_result_bytes - 8;
    driver.columns = {DbColumnView{"id", 20}, DbColumnView{"body", 25}};
    CHECK_EQ(driver.command({"select 1", {}, db_max_rows}, end).columns.size(), 2u);
    driver.columns = {DbColumnView{longest_name, 25}};
    CHECK_THROWS(driver.command({"select 1", {}, db_max_rows}, end));
}

TEST(db_rejected, "Keep only a well-formed SQLSTATE and stay a runtime_error for existing handlers") {
    static_assert(std::is_base_of_v<std::runtime_error, DbRejected>);
    static_assert(std::is_nothrow_copy_constructible_v<DbRejected>);
    const DbRejected unique("statement rejected", "23505");
    CHECK_EQ(unique.sqlstate(), "23505");
    CHECK_EQ(std::string(unique.what()), "statement rejected");
    const DbRejected copy = unique;
    CHECK_EQ(copy.sqlstate(), "23505");
    CHECK_EQ(DbRejected("x", "40P01").sqlstate(), "40P01");
    CHECK(DbRejected("x", "").sqlstate().empty());
    CHECK(DbRejected("x", "2350").sqlstate().empty());
    CHECK(DbRejected("x", "235050").sqlstate().empty());
    CHECK(DbRejected("x", "2350a").sqlstate().empty());
    CHECK(DbRejected("x", std::string_view("23\0" "05", 5)).sqlstate().empty());
    bool caught = false;
    try { throw DbRejected("statement rejected", "23503"); }
    catch (const std::runtime_error&) { caught = true; }
    CHECK(caught);
}
}
