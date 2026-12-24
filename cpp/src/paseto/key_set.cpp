// Domain: foundation-runtime
#include "portus/crypto.hpp"
#include "portus/paseto.hpp"

#include <stdexcept>
#include <utility>

namespace portus {

namespace {

constexpr std::size_t kPublicKeyBytes = 32;

const std::string* non_empty_string(const Json& item, std::string_view name) {
	const Json* value = item.find(name);
	if (!value || !value->is_string() || value->as_string().empty()) return nullptr;
	return &value->as_string();
}

}

PasetoKeySet parse_paseto_key_set(const Json& body, std::size_t max_entries) {
	PasetoKeySet out;
	const Json* keys = body.find("keys");
	if (!keys || !keys->is_array()) return out;
	const Json::Array& items = keys->items();
	if (items.size() > max_entries) throw std::length_error("paseto key set has too many keys");

	for (const Json& item : items) {
		const std::string* kid = non_empty_string(item, "kid");
		const std::string* encoded = non_empty_string(item, "public_key");
		if (!kid || !encoded) continue;
		//Node の Buffer.from(public_key, 'base64') と同じく寛容に復号し、32 バイトかどうかだけで決める
		//  (公開鍵の符号化の揺れで全ての鍵を落とさない。厳密にしても守れるものは無い)
		std::string key = base64_decode_lenient(*encoded);
		if (key.size() != kPublicKeyBytes) {
			out.skipped.push_back(PasetoSkippedKey{ *kid, key.size() });
			continue;
		}
		out.keys.push_back(PasetoPublicKey{ *kid, std::move(key) });
	}
	return out;
}

}
