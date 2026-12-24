// Domain: postgres-client
#include "connect.hpp"

namespace portus::pg {
namespace {
// Notices carry server text; they are neither logged nor returned.
void discard_notice(void*, const PGresult*) {}
}

ConnectParameters::ConnectParameters(const std::string& url, const PostgresPolicy& policy)
    : options_("-c statement_timeout=" + std::to_string(policy.statement_timeout.count())),
      keepalive_idle_(std::to_string(policy.keepalive_idle.count())) {
    add("dbname", url.c_str());
    add("options", options_.c_str());
    if (policy.keepalive_idle.count() > 0) {
        add("keepalives", "1");
        add("keepalives_idle", keepalive_idle_.c_str());
    } else {
        add("keepalives", "0");
    }
    add("client_encoding", "UTF8");
    if (!policy.application_name.empty()) add("application_name", policy.application_name.c_str());
    keywords_.push_back(nullptr);
    values_.push_back(nullptr);
}

void ConnectParameters::add(const char* keyword, const char* value) {
    keywords_.push_back(keyword);
    values_.push_back(value);
}

const char* ConnectParameters::find(std::string_view keyword) const noexcept {
    for (std::size_t index = 0; index < keywords_.size() && keywords_[index]; ++index) {
        if (keyword == keywords_[index]) return values_[index];
    }
    return nullptr;
}

// Use the same deadline across each socket libpq selects during connection setup.
PgHandle connect_postgres(const std::string& url, const PostgresPolicy& policy, DbDeadline deadline) {
    const ConnectParameters parameters(url, policy);
    require_time(deadline);
    // expand_dbname = 1 reads the URL; host name resolution inside libpq is synchronous.
    PgHandle connection(PQconnectStartParams(parameters.keywords(), parameters.values(), 1), PQfinish);
    require_time(deadline);
    if (!connection || PQstatus(connection.get()) == CONNECTION_BAD)
        throw DbDisconnected("PostgreSQL connection failed");
    PQsetNoticeReceiver(connection.get(), discard_notice, nullptr);
    auto status = PGRES_POLLING_WRITING;
    while (status == PGRES_POLLING_READING || status == PGRES_POLLING_WRITING || status == PGRES_POLLING_ACTIVE) {
        require_time(deadline);
        if (status != PGRES_POLLING_ACTIVE)
            wait_socket(*connection, status == PGRES_POLLING_WRITING, deadline);
        status = PQconnectPoll(connection.get());
    }
    require_time(deadline);
    if (status != PGRES_POLLING_OK || PQsetnonblocking(connection.get(), 1) != 0)
        throw DbDisconnected("PostgreSQL connection failed");
    return connection;
}
}
