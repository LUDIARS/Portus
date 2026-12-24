// Domain: postgres-client
#pragma once
#include <memory>
#include <libpq-fe.h>
#include "portus/db.hpp"

namespace portus::pg {
using PgHandle = std::unique_ptr<PGconn, decltype(&PQfinish)>;
using PgResult = std::unique_ptr<PGresult, decltype(&PQclear)>;

// Reject work when its absolute monotonic deadline has elapsed.
void require_time(DbDeadline deadline);
// Wait until the libpq socket is readable (or writable) without passing the deadline.
void wait_socket(PGconn& connection, bool writing, DbDeadline deadline);
// Bind text parameters and flush a single-row-mode command.
void send_query(PGconn& connection, const DbQuery& query, DbDeadline deadline);
// Read the next libpq result, or an empty handle after the command drains.
PgResult read_result(PGconn& connection, DbDeadline deadline);
}
