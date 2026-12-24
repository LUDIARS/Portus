// Domain: postgres-client
#include "../core/platform.hpp"
#include "wire.hpp"
#include <algorithm>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include "lorica/input_budget.hpp"

namespace portus::pg {
using Clock = std::chrono::steady_clock;

void require_time(DbDeadline deadline) {
    if (Clock::now() >= deadline) throw DbTimeout("PostgreSQL deadline expired");
}

namespace {
bool interrupted() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEINTR;
#else
    return errno == EINTR;
#endif
}

void flush_query(PGconn& connection, DbDeadline deadline) {
    for (int pending = PQflush(&connection); pending != 0; pending = PQflush(&connection)) {
        if (pending < 0) throw DbDisconnected("PostgreSQL command flush failed");
        wait_socket(connection, true, deadline);
        if (PQconsumeInput(&connection) != 1)
            throw DbDisconnected("PostgreSQL connection lost during send");
    }
}
}

// A signal or a rounded-up poll timeout must preserve the original deadline.
void wait_socket(PGconn& connection, bool writing, DbDeadline deadline) {
    const auto events = static_cast<short>(writing ? POLLIN | POLLOUT : POLLIN);
    const int socket = PQsocket(&connection);
    if (socket < 0) throw DbDisconnected("PostgreSQL socket unavailable");
    for (;;) {
        require_time(deadline);
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
        const auto timeout = std::clamp(remaining, std::chrono::milliseconds{1},
                                        std::chrono::milliseconds{(std::numeric_limits<int>::max)()});
        pollfd_t descriptor{};
#ifdef _WIN32
        descriptor.fd = static_cast<SOCKET>(socket);
#else
        descriptor.fd = socket;
#endif
        descriptor.events = events;
        const int ready = poll_sockets(&descriptor, 1, static_cast<int>(timeout.count()));
        if (ready < 0 && interrupted()) continue;
        if (ready < 0 || (descriptor.revents & POLLNVAL) != 0)
            throw DbDisconnected("PostgreSQL socket poll failed");
        if (ready == 0) continue;
        require_time(deadline);
        return;
    }
}

// libpq needs terminated text and a null pointer for SQL NULL. Reserve before taking pointers.
void send_query(PGconn& connection, const DbQuery& query, DbDeadline deadline) {
    const std::string sql(query.sql);
    std::vector<std::optional<std::string>> owned;
    std::vector<const char*> values;
    owned.reserve(query.params.size());
    values.reserve(query.params.size());
    lorica::input_budget budget({db_max_result_bytes, db_max_params, db_max_params, 1});
    for (const auto& parameter : query.params) {
        if (!budget.consume(parameter ? parameter->size() : 0, 1, parameter ? 1 : 0))
            throw std::length_error("PostgreSQL parameter budget exceeded");
        owned.emplace_back(parameter);
        values.push_back(owned.back() ? owned.back()->c_str() : nullptr);
    }
    require_time(deadline);
    if (PQsendQueryParams(&connection, sql.c_str(), static_cast<int>(values.size()), nullptr,
                          values.data(), nullptr, nullptr, 0) != 1 || PQsetSingleRowMode(&connection) != 1)
        throw DbDisconnected("PostgreSQL command could not be sent");
    flush_query(connection, deadline);
}

PgResult read_result(PGconn& connection, DbDeadline deadline) {
    require_time(deadline);
    while (PQisBusy(&connection) != 0) {
        wait_socket(connection, false, deadline);
        if (PQconsumeInput(&connection) != 1)
            throw DbDisconnected("PostgreSQL response read failed");
    }
    return PgResult(PQgetResult(&connection), PQclear);
}
}
