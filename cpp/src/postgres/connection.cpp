// Domain: postgres-client
#include "connection.hpp"
#include <algorithm>
#include "command_outcome.hpp"

namespace portus::pg {
PostgresConnection::PostgresConnection(std::chrono::milliseconds statement_timeout) noexcept
    : connection_(nullptr, PQfinish), statement_timeout_(statement_timeout) {}

void PostgresConnection::begin(DbDeadline deadline) {
    if (connection_ && PQtransactionStatus(connection_.get()) != PQTRANS_IDLE)
        throw std::logic_error("PostgreSQL transaction already active");
    run({"BEGIN", {}, 0}, deadline, nullptr, "BEGIN");
}

void PostgresConnection::commit(DbDeadline deadline) {
    if (connection_ && PQtransactionStatus(connection_.get()) != PQTRANS_INTRANS)
        throw std::logic_error("PostgreSQL transaction cannot commit");
    run({"COMMIT", {}, 0}, deadline, nullptr, "COMMIT");
}

void PostgresConnection::rollback(DbDeadline deadline) {
    if (connection_ && PQtransactionStatus(connection_.get()) == PQTRANS_IDLE) return;
    run({"ROLLBACK", {}, 0}, deadline, nullptr, "ROLLBACK");
}

void PostgresConnection::execute(const DbQuery& request, DbDeadline deadline, DbResult& result) {
    run(request, deadline, &result);
}

void PostgresConnection::run(const DbQuery& query, DbDeadline deadline, DbResult* rows,
                             std::string_view command_tag) {
    deadline = std::min(deadline, std::chrono::steady_clock::now() + statement_timeout_);
    require_time(deadline);
    if (!connection_) throw DbDisconnected("PostgreSQL lease invalidated");
    CommandOutcome outcome(rows, command_tag);
    try {
        send_query(*connection_, query, deadline);
        while (const auto response = read_result(*connection_, deadline)) outcome.observe(*response);
        if (PQstatus(connection_.get()) != CONNECTION_OK || !outcome.settled())
            throw DbDisconnected("PostgreSQL response incomplete");
    } catch (...) {
        // A partially consumed response or uncertain write must never enter the idle pool.
        connection_.reset();
        throw;
    }
    // A completed SQL error leaves the session usable (aborted inside a transaction).
    outcome.raise();
}
}
