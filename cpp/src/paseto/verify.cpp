// Domain: foundation-runtime
#include "v4_public.hpp"

#include "portus/text.hpp"

#include <utility>

namespace portus {

namespace detail {

std::optional<PasetoVerified> accept_v4_public_payload(const PasetoToken& token, const PasetoVerifyOptions& options) {
	Json payload;
	try {
		//Node の paseto は JSON.parse(Buffer) なので、BOM を残したまま不正な列だけを U+FFFD にして読む
		payload = Json::parse(utf8_decode_lossy(token.message, false), options.max_json_depth);
	} catch (const JsonError&) {
		return std::nullopt;	//署名は正しくても JSON でない payload は検証不成立 (例外を外へ出さない)
	}
	PasetoClaimOptions claims;
	claims.now_ms = options.now_ms;
	claims.audience = options.audience;
	if (validate_paseto_claims(payload, claims) != PasetoClaimStatus::ok) return std::nullopt;
	return PasetoVerified{ std::move(payload), token.footer };
}

}

std::optional<PasetoVerified> paseto_v4_public_verify(std::string_view token, std::string_view public_key, const PasetoVerifyOptions& options) {
	const auto parsed = detail::parse_v4_public_token(token, options.implicit_assertion, options.max_token_bytes);
	if (!parsed || !detail::verify_v4_public_signature(*parsed, public_key)) return std::nullopt;
	return detail::accept_v4_public_payload(*parsed, options);
}

}
