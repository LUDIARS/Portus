// Domain: service-access
#include "portus/service_trust.hpp"

#include <algorithm>
#include <map>
#include <utility>

#include "portus/text.hpp"

namespace portus {

namespace {

constexpr std::size_t kMaxLoginBytes = 256;
constexpr std::size_t kMaxActions = 32;	//1 つの証明に委ねられる操作の数

}

bool ServiceSubject::allows(std::string_view action) const {
	return std::find(actions.begin(), actions.end(), action) != actions.end();
}

struct ServiceTrust::Known {
	std::string revision;
	PasetoKeyRing signing_keys;
	std::map<std::string, ServicePeer, std::less<>> peers;	//サービス → 相手
	std::map<std::string, std::string, std::less<>> owners;	//鍵の指紋 → サービス

	bool add(const ServicePeer& peer) {
		if (!peers.emplace(peer.service, peer).second) return false;
		return std::all_of(peer.keys.begin(), peer.keys.end(), [&](const std::string& key) { return owners.emplace(key, peer.service).second; });
	}
	const ServicePeer* find(std::string_view service) const {
		const auto found = peers.find(service);
		return found == peers.end() ? nullptr : &found->second;
	}
};

ServiceTrust::ServiceTrust(std::string self, ServicePeer authority) : self_(std::move(self)), authority_(std::move(authority)) {
	authority_.inbound = authority_.outbound = true;
	replace({});	//一覧が届く前も、認証局だけは分かる
}

bool ServiceTrust::replace(ServiceRegister next) {
	const auto fresh = std::make_shared<Known>();
	fresh->revision = std::move(next.revision);
	if (fresh->signing_keys.merge(next.signing_keys).added != next.signing_keys.size()) return false;
	if (!authority_.service.empty() && !fresh->add(authority_)) return false;
	for (const ServicePeer& peer : next.peers) {
		if (peer.service == self_ || !fresh->add(peer)) return false;
	}
	std::lock_guard<std::mutex> lock(mutex_);
	known_ = fresh;
	return true;
}

std::shared_ptr<const ServiceTrust::Known> ServiceTrust::known() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return known_;
}

std::optional<std::string> ServiceTrust::service_for_key(std::string_view key_sha256) const {
	const auto now = known();
	const auto owner = now->owners.find(key_sha256);
	if (owner == now->owners.end()) return std::nullopt;
	const ServicePeer* peer = now->find(owner->second);
	if (!peer->inbound && !peer->outbound) return std::nullopt;
	return owner->second;
}

std::optional<Json> ServiceTrust::open_token(const ServiceCall& call, std::string_view token, std::string_view kind, std::string_view caller_claim,
	std::optional<std::int64_t> now_ms) const {
	const auto now = known();
	const ServicePeer* peer = now->find(call.connected_service);
	if (!peer || !peer->inbound) return std::nullopt;
	//接続した後に鍵が外れた相手も、ここで止まる
	if (std::find(peer->keys.begin(), peer->keys.end(), call.connected_key) == peer->keys.end()) return std::nullopt;
	PasetoVerifyOptions options;
	options.now_ms = now_ms;
	options.audience = self_;
	auto verified = now->signing_keys.verify_any(token, options);
	if (!verified) return std::nullopt;
	const Json& claims = verified->payload;
	const bool fits = claims.at("kind").as_string() == kind && claims.at("exp").is_string() && claims.at(caller_claim).as_string() == call.connected_service
		&& claims.at("cnf").at("spki").as_string() == call.connected_key
		&& claims.at("gen").is_number() && claims.at("gen").as_number() == static_cast<double>(peer->generation);
	if (!fits) return std::nullopt;
	return std::move(verified->payload);
}

bool ServiceTrust::accepts(const ServiceCall& call, std::optional<std::int64_t> now_ms) const {
	return open_token(call, call.service_auth, "service", "sub", now_ms).has_value();
}

std::optional<ServiceSubject> ServiceTrust::read_subject(const ServiceCall& call, std::string_view subject_auth, std::optional<std::int64_t> now_ms) const {
	const auto claims = open_token(call, subject_auth, "user_for_service", "act", now_ms);
	if (!claims) return std::nullopt;
	ServiceSubject out;
	out.user = claims->at("sub").as_string();
	out.login = claims->at("login").as_string();
	out.expires_at_ms = parse_iso8601_ms(claims->at("exp").as_string()).value_or(0);
	const Json& actions = claims->at("actions");
	if (out.user.empty() || out.login.empty() || out.login.size() > kMaxLoginBytes || !actions.is_array()) return std::nullopt;
	if (actions.items().empty() || actions.items().size() > kMaxActions) return std::nullopt;
	for (const Json& action : actions.items()) {
		if (!action.is_string() || action.as_string().empty()) return std::nullopt;
		out.actions.push_back(action.as_string());
	}
	return out;
}

bool ServiceTrust::may_call(std::string_view service) const {
	const auto now = known();
	const ServicePeer* peer = now->find(service);
	return peer && peer->outbound;
}

bool ServiceTrust::has_scope(std::string_view service, std::string_view scope) const {
	const auto now = known();
	const ServicePeer* peer = now->find(service);
	return peer && std::find(peer->scopes.begin(), peer->scopes.end(), scope) != peer->scopes.end();
}

std::string ServiceTrust::revision() const {
	return known()->revision;
}

}
