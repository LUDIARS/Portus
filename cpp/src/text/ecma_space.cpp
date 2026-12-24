// Domain: foundation-runtime
#include "portus/text.hpp"

namespace portus {

namespace {

struct Decoded {
	char32_t code_point;
	std::size_t length;
};

bool in_range(std::string_view s, std::size_t i, unsigned lower, unsigned upper) {
	if (i >= s.size()) return false;
	const unsigned byte = static_cast<unsigned char>(s[i]);
	return byte >= lower && byte <= upper;
}

//先頭の 1 文字を妥当な UTF-8 としてだけ読む。範囲は WHATWG の decoder と同じ (冗長表現・サロゲート・U+10FFFF 超を拒否)
std::optional<Decoded> decode_front(std::string_view s) {
	if (s.empty()) return std::nullopt;
	const unsigned lead = static_cast<unsigned char>(s[0]);
	if (lead <= 0x7F) return Decoded{ static_cast<char32_t>(lead), 1 };
	std::size_t length = 0;
	unsigned lower = 0x80;
	unsigned upper = 0xBF;
	char32_t cp = 0;
	if (lead >= 0xC2 && lead <= 0xDF) {
		length = 2;
		cp = static_cast<char32_t>(lead & 0x1F);
	} else if (lead >= 0xE0 && lead <= 0xEF) {
		length = 3;
		cp = static_cast<char32_t>(lead & 0x0F);
		if (lead == 0xE0) lower = 0xA0;
		if (lead == 0xED) upper = 0x9F;
	} else if (lead >= 0xF0 && lead <= 0xF4) {
		length = 4;
		cp = static_cast<char32_t>(lead & 0x07);
		if (lead == 0xF0) lower = 0x90;
		if (lead == 0xF4) upper = 0x8F;
	} else {
		return std::nullopt;
	}
	for (std::size_t i = 1; i < length; ++i) {
		if (!in_range(s, i, i == 1 ? lower : 0x80u, i == 1 ? upper : 0xBFu)) return std::nullopt;
		cp = static_cast<char32_t>((cp << 6) | (static_cast<unsigned char>(s[i]) & 0x3F));
	}
	return Decoded{ cp, length };
}

//末尾の 1 文字。UTF-8 は自己同期なので、継続バイトを最大 3 つ戻った位置から読み、末尾ちょうどで終わるものだけを文字とみなす
std::optional<char32_t> decode_back(std::string_view s) {
	if (s.empty()) return std::nullopt;
	std::size_t start = s.size() - 1;
	while (start > 0 && s.size() - start < 4 && (static_cast<unsigned char>(s[start]) & 0xC0) == 0x80) --start;
	const auto decoded = decode_front(s.substr(start));
	if (!decoded || decoded->length != s.size() - start) return std::nullopt;
	return decoded->code_point;
}

std::size_t encoded_length(char32_t cp) {
	if (cp < 0x80) return 1;
	if (cp < 0x800) return 2;
	if (cp < 0x10000) return 3;
	return 4;
}

}

bool is_ecma_whitespace(char32_t cp) {
	switch (cp) {
	case 0x0009: case 0x000A: case 0x000B: case 0x000C: case 0x000D:
	case 0x0020: case 0x00A0: case 0x1680:
	case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000: case 0xFEFF:
		return true;
	default:
		return cp >= 0x2000 && cp <= 0x200A;	//Zs の U+2000〜U+200A
	}
}

std::string_view ecma_trim(std::string_view utf8) {
	for (;;) {
		const auto front = decode_front(utf8);
		if (!front || !is_ecma_whitespace(front->code_point)) break;
		utf8.remove_prefix(front->length);
	}
	for (;;) {
		const auto back = decode_back(utf8);
		if (!back || !is_ecma_whitespace(*back)) break;
		utf8.remove_suffix(encoded_length(*back));
	}
	return utf8;
}

}
