// Domain: foundation-runtime
#include "v4_public.hpp"

#include <algorithm>
#include <utility>

namespace portus {

namespace {

constexpr std::size_t kPublicKeyBytes = 32;

bool is_storable(const PasetoPublicKey& entry) {
	return entry.key.size() == kPublicKeyBytes && !entry.kid.empty() && entry.kid.size() <= kPasetoMaxKidBytes;
}

}

PasetoKeyRing::PasetoKeyRing(std::size_t max_keys) : max_keys_(max_keys), keys_(std::make_shared<const Keys>()) {}

PasetoMergeResult PasetoKeyRing::merge(const std::vector<PasetoPublicKey>& keys) {
	PasetoMergeResult result;
	std::lock_guard<std::mutex> lock(mutex_);
	//読む側が持っている版は変えず、写しを直してから差し替える
	auto next = std::make_shared<Keys>(*keys_);
	for (const PasetoPublicKey& entry : keys) {
		if (!is_storable(entry)) {
			result.rejected.push_back(entry.kid.substr(0, kPasetoMaxKidBytes));
			continue;
		}
		const auto found = std::find_if(next->begin(), next->end(), [&](const PasetoPublicKey& k) { return k.kid == entry.kid; });
		if (found != next->end()) {
			found->key = entry.key;
			++result.replaced;
			continue;
		}
		if (next->size() >= max_keys_) {
			result.rejected.push_back(entry.kid);
			continue;
		}
		next->push_back(entry);
		++result.added;
	}
	keys_ = std::move(next);
	return result;
}

std::optional<PasetoVerified> PasetoKeyRing::verify_any(std::string_view token, const PasetoVerifyOptions& options) const {
	std::shared_ptr<const Keys> keys;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		keys = keys_;
	}
	if (keys->empty()) return std::nullopt;
	//分解は 1 回だけ行い、鍵ごとには署名の照合だけを繰り返す
	const auto parsed = detail::parse_v4_public_token(token, options.implicit_assertion, options.max_token_bytes);
	if (!parsed) return std::nullopt;
	for (const PasetoPublicKey& key : *keys) {
		if (!detail::verify_v4_public_signature(*parsed, key.key)) continue;
		//Node 版と同じく、claim が通らなければ次の鍵へ進む
		if (auto verified = detail::accept_v4_public_payload(*parsed, options)) return verified;
	}
	return std::nullopt;
}

std::size_t PasetoKeyRing::size() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return keys_->size();
}

}
