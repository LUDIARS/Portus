// Domain: postgres-client
#pragma once
#include <string_view>
#include <libpq-fe.h>
#include "portus/db.hpp"

namespace portus::pg {
// Classifies the libpq results of one command while it drains, then reports the final state.
// observe throws for responses that cannot be drained safely; the caller then discards the session.
class CommandOutcome {
public:
    // rows is null for transaction control, where any row is a protocol surprise.
    // expected_tag, when not empty, must equal the final command tag (for example "COMMIT").
    CommandOutcome(DbResult* rows, std::string_view expected_tag) noexcept;
    // The recorded SQLSTATE views this object's own storage.
    CommandOutcome(const CommandOutcome&) = delete;
    CommandOutcome& operator=(const CommandOutcome&) = delete;

    // Record one result returned by PQgetResult.
    void observe(PGresult& response);
    // Record a completed server error by its SQLSTATE (null when libpq reported none).
    void observe_error(const char* sqlstate);
    // True once a final result (success or completed error) has been seen.
    bool settled() const noexcept { return state_ != State::pending; }
    // Return on success. Throw DbTimeout for a server-side cancel (57014), DbRejected for another
    // completed error or an unexpected command tag, and DbDisconnected when nothing final arrived.
    void raise() const;

private:
    enum class State { pending, success, rejected, timed_out };
    void settle(State state);

    DbResult* rows_;
    std::string_view expected_tag_;
    State state_ = State::pending;
    std::string_view sqlstate_;
    char sqlstate_storage_[5] = {};
};
}
