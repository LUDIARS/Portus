// Domain: postgres-client
#pragma once
#include <cstdint>
#include <libpq-fe.h>
#include "portus/db.hpp"

namespace portus::pg {
// Copy validated nullable fields of a single-row-mode result into the Portus result budget.
void append_row(const PGresult& row, DbResult& result);
// Copy the column names and type OIDs of a completed command into the result.
void describe_columns(const PGresult& response, DbResult& result);
// Read PQcmdTuples text: empty means no count; anything but at most 20 decimal digits within 64 bits
// is an unreadable response (DbDisconnected), because the command may already have taken effect.
std::uint64_t parse_affected_rows(const char* text);
}
