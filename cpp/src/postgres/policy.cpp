// Domain: postgres-client
#include "policy.hpp"
#include <stdexcept>

namespace portus::pg {
namespace {
// Zero would disable the bound, and the upper cap keeps now + timeout and the libpq integer text in range.
bool positive_bounded(std::chrono::milliseconds value) {
    return value.count() > 0 && value <= postgres_max_timeout;
}

// PostgreSQL truncates longer names and replaces non-ASCII bytes; refuse both instead of altering them.
bool valid_application_name(std::string_view name) {
    if (name.size() > postgres_max_application_name_bytes) return false;
    for (const char c : name) {
        if (c < 0x20 || c > 0x7E) return false;
    }
    return true;
}
}

void validate_url(std::string_view url) {
    if (url.size() > postgres_max_url_bytes || url.find('\0') != std::string_view::npos
        || (!url.starts_with("postgres://") && !url.starts_with("postgresql://")))
        throw std::invalid_argument("PostgreSQL connection URL must be a postgres:// or postgresql:// URI");
}

void validate_policy(const PostgresPolicy& policy) {
    if (policy.capacity == 0 || policy.capacity > postgres_max_capacity)
        throw std::invalid_argument("PostgreSQL pool capacity out of range");
    if (!positive_bounded(policy.acquire_timeout) || !positive_bounded(policy.connect_timeout)
        || !positive_bounded(policy.statement_timeout) || !positive_bounded(policy.idle_timeout))
        throw std::invalid_argument("PostgreSQL timeout out of range");
    // keepalive_idle is in seconds. Comparing it with the millisecond cap would multiply it by 1000 and
    // overflow for huge values, so the cap is converted down instead (24 hours divides evenly).
    constexpr auto max_keepalive = std::chrono::duration_cast<std::chrono::seconds>(postgres_max_timeout);
    if (policy.keepalive_idle.count() < 0 || policy.keepalive_idle > max_keepalive)
        throw std::invalid_argument("PostgreSQL keepalive out of range");
    if (!valid_application_name(policy.application_name))
        throw std::invalid_argument("PostgreSQL application_name must be printable ASCII of at most 63 bytes");
}
}
