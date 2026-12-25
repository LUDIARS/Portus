// Domain: foundation-runtime
#include "portus/paseto.hpp"
#include "portus/text.hpp"
#include "portus/util.hpp"

namespace portus {

namespace {

bool is_string_if_present(const Json& payload, std::string_view name) {
	const Json* value = payload.find(name);
	return !value || value->is_string();
}

//在れば日時の文字列として読む。無ければ true で out は空、読めなければ false
//  Node の paseto は new Date(x).getTime() が偽になる値 (NaN と エポック 0 ちょうど) を不正とする
bool read_time_claim(const Json& payload, std::string_view name, std::optional<std::int64_t>& out) {
	out.reset();
	const Json* value = payload.find(name);
	if (!value) return true;
	if (!value->is_string()) return false;
	const auto ms = parse_iso8601_ms(value->as_string());
	if (!ms || *ms == 0) return false;
	out = ms;
	return true;
}

//発行した側の時計が進んでいる分だけは、まだ来ていない時刻とみなさない。先に大小を見るので、差は桁あふれしない
bool is_in_future(std::int64_t at, std::int64_t now) {
	return at > now && at - now > kPasetoMaxFutureSkewMs;
}

//設定の漏れ (時刻 0・空の audience) は、緩い検査で通すのではなくどのトークンも通さない側へ倒す
bool has_valid_options(const PasetoClaimOptions& options) {
	if (options.now_ms && *options.now_ms <= 0) return false;
	if (options.audience && options.audience->empty()) return false;
	return true;
}

}

PasetoClaimStatus validate_paseto_claims(const Json& payload, const PasetoClaimOptions& options) {
	if (!has_valid_options(options)) return PasetoClaimStatus::invalid_options;
	if (!payload.is_object()) return PasetoClaimStatus::not_object;
	if (!is_string_if_present(payload, "iss") || !is_string_if_present(payload, "sub") || !is_string_if_present(payload, "aud")) {
		return PasetoClaimStatus::malformed_claim;
	}
	if (options.audience) {
		const Json* aud = payload.find("aud");
		if (!aud || aud->as_string() != *options.audience) return PasetoClaimStatus::audience_mismatch;
	}

	std::optional<std::int64_t> iat;
	std::optional<std::int64_t> nbf;
	std::optional<std::int64_t> exp;
	if (!read_time_claim(payload, "iat", iat) || !read_time_claim(payload, "nbf", nbf) || !read_time_claim(payload, "exp", exp)) {
		return PasetoClaimStatus::malformed_claim;
	}
	const std::int64_t now = options.now_ms ? *options.now_ms : now_ms();
	if (iat && is_in_future(*iat, now)) return PasetoClaimStatus::issued_in_future;
	if (nbf && is_in_future(*nbf, now)) return PasetoClaimStatus::not_yet_active;
	if (exp && *exp <= now) return PasetoClaimStatus::expired;
	return PasetoClaimStatus::ok;
}

}
