// Domain: service-access
#include "portus/service_trust.hpp"

#include "portus/crypto.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace portus {

namespace {

constexpr std::size_t kMaxPeers = 1024;
constexpr std::size_t kMaxKeysPerPeer = 8;
constexpr std::size_t kMaxScopes = 256;
constexpr std::size_t kMaxNameBytes = 128;
constexpr std::size_t kKeyHexBytes = 64;
constexpr double kMaxInteger = 9007199254740991.0;	//2^53 - 1

std::string text(const Json& item, std::string_view key) {
	const std::string& value = item.at(key).as_string();
	return value.size() <= kMaxNameBytes ? value : std::string();
}

bool is_key(std::string_view value) {
	return value.size() == kKeyHexBytes && std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

//文字列だけの配列。1 つでも違えば空
std::optional<std::vector<std::string>> texts(const Json& item, std::string_view key, std::size_t most, bool (*allowed)(std::string_view)) {
	const Json& list = item.at(key);
	if (!list.is_array() || list.items().size() > most) return std::nullopt;
	std::vector<std::string> out;
	for (const Json& entry : list.items()) {
		if (!allowed(entry.as_string())) return std::nullopt;
		out.push_back(entry.as_string());
	}
	return out;
}

bool is_name(std::string_view value) {
	return !value.empty() && value.size() <= kMaxNameBytes;
}

std::optional<ServicePeer> read_peer(const Json& item) {
	ServicePeer peer;
	peer.service = text(item, "service");
	auto keys = texts(item, "keys", kMaxKeysPerPeer, is_key);
	auto scopes = texts(item, "scopes", kMaxScopes, is_name);
	const double generation = item.at("generation").as_number(-1);
	if (peer.service.empty() || !keys || !scopes || !(generation >= 0 && generation <= kMaxInteger) || std::trunc(generation) != generation
		|| !item.at("inbound").is_bool() || !item.at("outbound").is_bool()) return std::nullopt;
	peer.keys = std::move(*keys);
	peer.scopes = std::move(*scopes);
	peer.generation = static_cast<std::int64_t>(generation);
	peer.inbound = item.at("inbound").as_bool();
	peer.outbound = item.at("outbound").as_bool();
	return peer;
}

}

std::optional<ServiceRegister> parse_service_register(const Json& body) {
	ServiceRegister out;
	out.revision = text(body, "revision");
	const Json& signing = body.at("signingKeys");
	const Json& peers = body.at("peers");
	if (out.revision.empty() || !signing.is_array() || !peers.is_array() || signing.items().size() > kPasetoMaxKeySetEntries || peers.items().size() > kMaxPeers) return std::nullopt;
	for (const Json& item : signing.items()) {
		PasetoPublicKey key{ text(item, "kid"), {} };
		if (key.kid.empty() || !base64_decode(item.at("publicKey").as_string(), key.key) || key.key.size() != 32) return std::nullopt;
		out.signing_keys.push_back(std::move(key));
	}
	std::set<std::string, std::less<>> services;
	std::set<std::string, std::less<>> keys;
	for (const Json& item : peers.items()) {
		auto peer = read_peer(item);
		if (!peer || !services.insert(peer->service).second) return std::nullopt;
		for (const std::string& key : peer->keys) {
			if (!keys.insert(key).second) return std::nullopt;
		}
		out.peers.push_back(std::move(*peer));
	}
	return out;
}

}
