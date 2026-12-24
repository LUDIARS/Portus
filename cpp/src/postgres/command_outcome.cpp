// Domain: postgres-client
#include "command_outcome.hpp"
#include "result_copy.hpp"

namespace portus::pg {
namespace {
constexpr std::string_view query_canceled = "57014";
}

CommandOutcome::CommandOutcome(DbResult* rows, std::string_view expected_tag) noexcept
    : rows_(rows), expected_tag_(expected_tag) {}

void CommandOutcome::observe(PGresult& response) {
    switch (PQresultStatus(&response)) {
        case PGRES_SINGLE_TUPLE:
            if (!rows_ || settled()) throw DbDisconnected("Unexpected PostgreSQL transaction response");
            append_row(response, *rows_);
            return;
        case PGRES_COMMAND_OK:
        case PGRES_TUPLES_OK: {
            if (!expected_tag_.empty() && expected_tag_ != std::string_view(PQcmdStatus(&response))) {
                settle(State::rejected);
                return;
            }
            // Only command asks for the description and count; query keeps Actio's rows-only reading.
            if (rows_ && rows_->wants_metadata()) {
                if (PQnfields(&response) > 0) describe_columns(response, *rows_);
                rows_->set_affected_rows(parse_affected_rows(PQcmdTuples(&response)));
            }
            settle(State::success);
            return;
        }
        case PGRES_FATAL_ERROR:
            observe_error(PQresultErrorField(&response, PG_DIAG_SQLSTATE));
            return;
        default:
            // COPY and protocol errors cannot be drained as ordinary result rows.
            throw DbDisconnected("Unsupported PostgreSQL command response");
    }
}

void CommandOutcome::observe_error(const char* sqlstate) {
    // libpq reports transport loss without a SQLSTATE; the command's effect is then unknown.
    if (!sqlstate) throw DbDisconnected("PostgreSQL command response lost");
    // Scan at most one byte past a five-character code; longer text is not a SQLSTATE.
    std::size_t length = 0;
    while (length <= sizeof(sqlstate_storage_) && sqlstate[length] != '\0') ++length;
    const std::string_view code(sqlstate, length);
    if (code == query_canceled) {
        settle(State::timed_out);
        return;
    }
    if (code.size() == sizeof(sqlstate_storage_)) {
        for (std::size_t index = 0; index < code.size(); ++index) sqlstate_storage_[index] = code[index];
        sqlstate_ = std::string_view(sqlstate_storage_, code.size());
    }
    // DbRejected drops a code outside [0-9A-Z]{5}.
    settle(State::rejected);
}

// One extended-protocol command yields exactly one final result.
void CommandOutcome::settle(State state) {
    if (settled()) throw DbDisconnected("Unexpected PostgreSQL command response");
    state_ = state;
}

void CommandOutcome::raise() const {
    switch (state_) {
        case State::success:
            return;
        case State::timed_out:
            throw DbTimeout("PostgreSQL statement canceled");
        case State::rejected:
            throw DbRejected("PostgreSQL statement rejected", sqlstate_);
        case State::pending:
            break;
    }
    throw DbDisconnected("PostgreSQL response incomplete");
}
}
