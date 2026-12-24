// Domain: postgres-client
#pragma once
#include <string>
#include <string_view>
#include <vector>
#include "portus/postgres.hpp"
#include "wire.hpp"

namespace portus::pg {
// libpq keyword/value arrays. The URL comes first, so the policy's values override the same keys in the URL.
// Pointers refer to url, policy and this object; all three must outlive the arrays.
class ConnectParameters {
public:
    ConnectParameters(const std::string& url, const PostgresPolicy& policy);
    ConnectParameters(const ConnectParameters&) = delete;
    ConnectParameters& operator=(const ConnectParameters&) = delete;

    // Null-terminated keyword array for PQconnectStartParams.
    const char* const* keywords() const noexcept { return keywords_.data(); }
    // Null-terminated value array matching keywords().
    const char* const* values() const noexcept { return values_.data(); }
    // Value passed for keyword, or nullptr when it is not passed.
    const char* find(std::string_view keyword) const noexcept;

private:
    void add(const char* keyword, const char* value);

    std::string options_;
    std::string keepalive_idle_;
    std::vector<const char*> keywords_;
    std::vector<const char*> values_;
};

// Open a libpq session for the policy, waiting on its sockets only until the deadline.
PgHandle connect_postgres(const std::string& url, const PostgresPolicy& policy, DbDeadline deadline);
}
