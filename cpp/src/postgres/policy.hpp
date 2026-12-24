// Domain: postgres-client
#pragma once
#include <string_view>
#include "portus/postgres.hpp"

namespace portus::pg {
// Throw std::invalid_argument unless url is a bounded postgres:// or postgresql:// URI without NUL.
// The message never contains the URL, which may carry a password.
void validate_url(std::string_view url);
// Throw std::invalid_argument when a policy limit is outside the supported range.
void validate_policy(const PostgresPolicy& policy);
}
