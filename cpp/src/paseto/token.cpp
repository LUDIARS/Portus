// Domain: foundation-runtime
#include "v4_public.hpp"

#include "portus/crypto.hpp"

#include <lorica/byte_view.hpp>
#include <lorica/checked_size.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <utility>

namespace portus {

namespace {

constexpr std::string_view kHeader = "v4.public.";
constexpr std::size_t kSignatureBytes = 64;
constexpr std::size_t kLengthBytes = 8;

//LE64: 64 ビット符号無しの小端。最上位ビットは常に 0 にする (PASETO 仕様の PAE)
void append_le64(std::string& out, std::uint64_t n) {
	for (std::size_t i = 0; i < kLengthBytes; ++i) {
		const std::uint64_t byte = i == kLengthBytes - 1 ? (n & 0x7F) : (n & 0xFF);
		out.push_back(static_cast<char>(byte));
		n >>= 8;
	}
}

//PAE(pieces) = LE64(個数) || 各要素の (LE64(長さ) || 要素)。全体の長さは桁あふれを検査してから確保する
std::optional<std::string> pre_auth_encode(std::initializer_list<std::string_view> pieces) {
	std::optional<std::size_t> total = kLengthBytes;
	for (const std::string_view piece : pieces) {
		if (total) total = lorica::checked_add(*total, kLengthBytes);
		if (total) total = lorica::checked_add(*total, piece.size());
	}
	if (!total) return std::nullopt;
	std::string out;
	out.reserve(*total);
	append_le64(out, pieces.size());
	for (const std::string_view piece : pieces) {
		append_le64(out, piece.size());
		out.append(piece.data(), piece.size());
	}
	return out;
}

}

namespace detail {

std::optional<PasetoToken> parse_v4_public_token(std::string_view token, std::string_view implicit_assertion, std::size_t max_token_bytes) {
	//外から来るトークンは上限の内側にあるものだけを読む
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): 同じバイト列を std::byte で見る (§C2.5)
	if (!lorica::byte_view::make(reinterpret_cast<const std::byte*>(token.data()), token.size(), max_token_bytes)) return std::nullopt;
	if (token.substr(0, kHeader.size()) != kHeader) return std::nullopt;

	const std::string_view rest = token.substr(kHeader.size());
	std::string_view body = rest;
	std::string_view footer;
	const auto dot = rest.find('.');
	if (dot != std::string_view::npos) {
		body = rest.substr(0, dot);
		footer = rest.substr(dot + 1);
		if (footer.find('.') != std::string_view::npos) return std::nullopt;
	}

	PasetoToken out;
	std::string decoded;
	if (!base64url_decode_strict(body, decoded) || decoded.size() < kSignatureBytes) return std::nullopt;
	//"v4.public.<本体>." の空のフッタは長さ 0 の f として署名対象に入る (Node の paseto と同じ)
	if (!base64url_decode_strict(footer, out.footer)) return std::nullopt;
	const std::size_t message_size = decoded.size() - kSignatureBytes;
	out.signature = decoded.substr(message_size);
	decoded.resize(message_size);
	out.message = std::move(decoded);

	auto signed_bytes = pre_auth_encode({ kHeader, out.message, out.footer, implicit_assertion });
	if (!signed_bytes) return std::nullopt;
	out.signed_bytes = std::move(*signed_bytes);
	return out;
}

bool verify_v4_public_signature(const PasetoToken& token, std::string_view public_key) {
	return ed25519_verify(public_key, token.signed_bytes, token.signature);
}

}

std::optional<PasetoOpened> paseto_v4_public_open(std::string_view token, std::string_view public_key,
	std::string_view implicit_assertion, std::size_t max_token_bytes) {
	auto parsed = detail::parse_v4_public_token(token, implicit_assertion, max_token_bytes);
	if (!parsed || !detail::verify_v4_public_signature(*parsed, public_key)) return std::nullopt;
	return PasetoOpened{ std::move(parsed->message), std::move(parsed->footer) };
}

}
