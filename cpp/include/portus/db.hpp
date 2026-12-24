// Domain: data-paging
#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace portus {

using DbDeadline = std::chrono::steady_clock::time_point;
using DbText = std::optional<std::string_view>;
using DbRow = std::vector<std::optional<std::string>>;
inline constexpr std::size_t db_max_sql_bytes = 64 * 1024;
inline constexpr std::size_t db_max_params = 64;
inline constexpr std::size_t db_max_value_bytes = 1024 * 1024;
inline constexpr std::size_t db_max_rows = 1024;
inline constexpr std::size_t db_max_columns = 128;
inline constexpr std::size_t db_max_result_bytes = 16 * 1024 * 1024;
inline constexpr std::size_t db_max_column_name_bytes = 1024;

// Borrowed text and parameters are valid for the synchronous call only.
struct DbQuery {
    std::string_view sql;
    std::vector<DbText> params;
    std::size_t max_rows;
};

// Owned column name with the driver's type identifier (PostgreSQL type OID, 0 when unknown).
struct DbColumn {
    std::string name;
    std::uint32_t type_oid;
};

// Borrowed column description, valid while the driver's result buffer is alive.
struct DbColumnView {
    std::string_view name;
    std::uint32_t type_oid;
};

// Owned rows with the row description and the row count reported by the command tag.
struct DbCommandResult {
    std::vector<DbColumn> columns;
    std::vector<DbRow> rows;
    std::uint64_t affected_rows = 0;
};

// The pool wait, connect or statement exceeded its deadline.
class DbTimeout : public std::runtime_error { using std::runtime_error::runtime_error; };
// Transport loss can leave the outcome of a write unknown.
class DbDisconnected : public std::runtime_error { using std::runtime_error::runtime_error; };

// The server completed the command with an error. Only the SQLSTATE is kept, never values or detail text.
class DbRejected : public std::runtime_error {
public:
    // A SQLSTATE that is not exactly five characters of [0-9A-Z] is dropped.
    DbRejected(const char* message, std::string_view sqlstate);
    // Five-character code such as "23505", or empty when the server reported none.
    std::string_view sqlstate() const noexcept { return std::string_view(sqlstate_, length_); }

private:
    char sqlstate_[5] = {};
    std::size_t length_ = 0;
};

// Query-scoped destination for driver rows. Never retain it after execute returns.
class DbResult {
public:
    // Copy one row while the driver's column buffers are still valid.
    void append(const std::vector<DbText>& fields);
    // Copy the row description once per command. Names share the result byte budget with values.
    void describe(const std::vector<DbColumnView>& columns);
    // Record the row count the server reported for the command.
    void set_affected_rows(std::uint64_t count) noexcept { affected_rows_ = count; }
    // True for DbConnection::command. Drivers read the row description and the affected-row count only
    // then, so query keeps its rows-only checks and budget.
    bool wants_metadata() const noexcept { return metadata_; }
    DbResult(const DbResult&) = delete;
    DbResult& operator=(const DbResult&) = delete;
private:
    friend class DbConnection;
    DbResult(std::size_t limit, bool metadata) : limit_(limit), metadata_(metadata) {}
    std::size_t limit_;
    bool metadata_;
    std::size_t bytes_ = 0;
    std::vector<DbRow> rows_;
    std::vector<DbColumn> columns_;
    bool described_ = false;
    std::uint64_t affected_rows_ = 0;
};

// Exclusive worker-side lease. Destruction returns a clean session or discards it.
class DbConnection {
public:
    virtual ~DbConnection() = default;
    // Bind nullable UTF-8 text parameters and return owned rows.
    std::vector<DbRow> query(const DbQuery& request, DbDeadline deadline);
    // Same as query, also returning column names, type identifiers and the affected-row count.
    DbCommandResult command(const DbQuery& request, DbDeadline deadline);
    // Start a transaction on this lease's physical connection. A refusal before anything is sent, such as
    // a transaction already active on the lease, is a std::logic_error.
    virtual void begin(DbDeadline deadline) = 0;
    // Confirm the transaction, propagating any uncertain outcome.
    virtual void commit(DbDeadline deadline) = 0;
    // Abort the transaction or invalidate the session if recovery fails.
    virtual void rollback(DbDeadline deadline) = 0;
private:
    virtual void execute(const DbQuery& request, DbDeadline deadline, DbResult& result) = 0;
};

// Driver-owned pool shared by DB workers.
class DbPool {
public:
    virtual ~DbPool() = default;
    // Return a non-null exclusive lease or throw within the time budget.
    virtual std::unique_ptr<DbConnection> acquire(DbDeadline deadline) = 0;
};
}
