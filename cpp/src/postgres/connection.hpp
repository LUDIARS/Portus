// Domain: postgres-client
#pragma once
#include <chrono>
#include <string_view>
#include "wire.hpp"

namespace portus::pg {
// One physical session leased to one worker. Mutated only by the worker owning the lease.
class PostgresConnection : public DbConnection {
public:
    // Set the per-command cap for this lease.
    explicit PostgresConnection(std::chrono::milliseconds statement_timeout) noexcept;
    // Open a transaction on this session.
    void begin(DbDeadline deadline) override;
    // Require PostgreSQL to confirm an actual commit.
    void commit(DbDeadline deadline) override;
    // Restore an idle session after a completed SQL error or explicit abort.
    void rollback(DbDeadline deadline) override;

protected:
    PgHandle connection_;

private:
    void execute(const DbQuery& request, DbDeadline deadline, DbResult& result) override;
    void run(const DbQuery& query, DbDeadline deadline, DbResult* rows, std::string_view command_tag = {});
    const std::chrono::milliseconds statement_timeout_;
};
}
