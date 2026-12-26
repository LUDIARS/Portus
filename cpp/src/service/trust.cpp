// Domain: service-access
#include "portus/service_trust.hpp"

#include <algorithm>
#include <map>
#include <utility>

namespace portus {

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

bool ServiceTrust::accepts(const ServiceCall& call, std::optional<std::int64_t> now_ms) const {
	const auto now = known();
	const ServicePeer* peer = now->find(call.connected_service);
	if (!peer || !peer->inbound) return false;
	//接続した後に鍵が外れた相手も、ここで止まる
	if (std::find(peer->keys.begin(), peer->keys.end(), call.connected_key) == peer->keys.end()) return false;
	PasetoVerifyOptions options;
	options.now_ms = now_ms;
	options.audience = self_;
	const auto verified = now->signing_keys.verify_any(call.service_auth, options);
	if (!verified) return false;
	const Json& claims = verified->payload;
	return claims.at("kind").as_string() == "service" && claims.at("exp").is_string() && claims.at("sub").as_string() == call.connected_service
		&& claims.at("cnf").at("spki").as_string() == call.connected_key
		&& claims.at("gen").is_number() && claims.at("gen").as_number() == static_cast<double>(peer->generation);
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
