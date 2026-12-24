// Domain: postgres-client
#include "test.hpp"
#include <string>
#include "connect.hpp"
#include "policy.hpp"

namespace {
using namespace portus;
using namespace std::chrono_literals;

// Actio's former fixed values, with connect_timeout equal to acquire_timeout.
PostgresPolicy actio_policy() { return {10, 10s, 7000ms, 15s, 30s, 10s, ""}; }
// Node Aedilis: max 4, 5 s connection wait, 10 s statement_timeout, 30 s idle, application_name aedilis.
PostgresPolicy aedilis_policy() { return {4, 5000ms, 10000ms, 0s, 30000ms, 5000ms, "aedilis"}; }

bool rejects(const PostgresPolicy& policy) {
    try {
        pg::validate_policy(policy);
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

bool rejects_url(std::string_view url) {
    try {
        pg::validate_url(url);
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

TEST(pg_policy_accepts, "Accept the policies of Actio and Aedilis") {
    pg::validate_policy(actio_policy());
    pg::validate_policy(aedilis_policy());
    auto widest = aedilis_policy();
    widest.capacity = postgres_max_capacity;
    widest.acquire_timeout = postgres_max_timeout;
    widest.application_name = std::string(postgres_max_application_name_bytes, 'a');
    widest.keepalive_idle = std::chrono::hours(24);
    pg::validate_policy(widest);
}

TEST(pg_policy_rejects, "Refuse limits that would disable a bound or overflow a deadline") {
    auto policy = aedilis_policy();
    policy.capacity = 0;
    CHECK(rejects(policy));
    policy.capacity = postgres_max_capacity + 1;
    CHECK(rejects(policy));
    policy = aedilis_policy();
    policy.acquire_timeout = 0ms;
    CHECK(rejects(policy));
    policy.acquire_timeout = -1ms;
    CHECK(rejects(policy));
    policy.acquire_timeout = postgres_max_timeout + 1ms;
    CHECK(rejects(policy));
    policy = aedilis_policy();
    policy.connect_timeout = 0ms;
    CHECK(rejects(policy));
    policy = aedilis_policy();
    policy.statement_timeout = 0ms;
    CHECK(rejects(policy));
    policy = aedilis_policy();
    policy.idle_timeout = 0ms;
    CHECK(rejects(policy));
    policy = aedilis_policy();
    policy.keepalive_idle = -1s;
    CHECK(rejects(policy));
    policy.keepalive_idle = 25h;
    CHECK(rejects(policy));
    policy.keepalive_idle = 86401s;
    CHECK(rejects(policy));
    // Converting these to milliseconds would overflow; the check must still refuse them.
    policy.keepalive_idle = (std::chrono::seconds::max)();
    CHECK(rejects(policy));
    policy.keepalive_idle = (std::chrono::seconds::min)();
    CHECK(rejects(policy));
}

TEST(pg_policy_application_name, "Refuse application names PostgreSQL would truncate or rewrite") {
    auto policy = aedilis_policy();
    policy.application_name = std::string(postgres_max_application_name_bytes + 1, 'a');
    CHECK(rejects(policy));
    policy.application_name = "a\x01";
    CHECK(rejects(policy));
    policy.application_name = "a\x7f";
    CHECK(rejects(policy));
    policy.application_name = "\xe6\x97\xa5";
    CHECK(rejects(policy));
}

TEST(pg_url, "Accept only bounded postgres URIs without NUL") {
    CHECK(!rejects_url("postgres://aedilis_app@127.0.0.1:5432/aedilis"));
    CHECK(!rejects_url("postgresql://localhost/actio"));
    CHECK(rejects_url(""));
    CHECK(rejects_url("host=localhost dbname=actio"));
    CHECK(rejects_url("POSTGRES://localhost/actio"));
    CHECK(rejects_url("mysql://localhost/actio"));
    CHECK(rejects_url(std::string_view("postgres://h/db\0x", 17)));
    std::string longest = "postgres://h/" + std::string(postgres_max_url_bytes - 13, 'd');
    CHECK(!rejects_url(longest));
    longest.push_back('d');
    CHECK(rejects_url(longest));
}

TEST(pg_connect_parameters, "Pass the policy after the URL so the policy wins over URL settings") {
    const std::string url = "postgresql://aedilis_app@127.0.0.1/aedilis?application_name=other";
    const auto aedilis = aedilis_policy();
    const pg::ConnectParameters parameters(url, aedilis);
    CHECK_EQ(std::string(parameters.keywords()[0]), "dbname");
    CHECK_EQ(std::string(parameters.values()[0]), url);
    CHECK_EQ(std::string(parameters.find("options")), "-c statement_timeout=10000");
    CHECK_EQ(std::string(parameters.find("application_name")), "aedilis");
    CHECK_EQ(std::string(parameters.find("keepalives")), "0");
    CHECK(parameters.find("keepalives_idle") == nullptr);
    CHECK_EQ(std::string(parameters.find("client_encoding")), "UTF8");

    const auto actio = actio_policy();
    const pg::ConnectParameters defaults(url, actio);
    CHECK_EQ(std::string(defaults.find("options")), "-c statement_timeout=7000");
    CHECK_EQ(std::string(defaults.find("keepalives")), "1");
    CHECK_EQ(std::string(defaults.find("keepalives_idle")), "15");
    CHECK(defaults.find("application_name") == nullptr);
    std::size_t count = 0;
    while (defaults.keywords()[count]) ++count;
    CHECK(defaults.values()[count] == nullptr);
}
}
