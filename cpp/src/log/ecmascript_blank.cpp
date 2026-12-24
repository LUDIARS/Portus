// Domain: observability
#include "ecmascript_blank.hpp"

#include <cstddef>
#include <optional>

namespace portus::detail {

namespace {

struct Decoded {
	char32_t code;
	std::size_t length;
};

bool in_range(unsigned char c, unsigned char low, unsigned char high) { return c >= low && c <= high; }

//先頭の 1 文字を、正しい UTF-8 の 1〜3 バイトの並びとして復号する。それ以外は空
//  (4 バイトの文字に空白は無いので、ここでは不正な並びと同じく「空白でない」に落としてよい)
std::optional<Decoded> decode_bmp(std::string_view text) {
	const auto lead = static_cast<unsigned char>(text[0]);
	if (lead < 0x80) return Decoded{ static_cast<char32_t>(lead), 1 };

	std::size_t length = 0;
	char32_t code = 0;
	unsigned char low = 0x80;
	unsigned char high = 0xBF;
	if (in_range(lead, 0xC2, 0xDF)) {
		length = 2;
		code = static_cast<char32_t>(lead & 0x1F);
	} else if (in_range(lead, 0xE0, 0xEF)) {
		length = 3;
		code = static_cast<char32_t>(lead & 0x0F);
		if (lead == 0xE0) low = 0xA0;	//冗長な表現
		if (lead == 0xED) high = 0x9F;	//サロゲート
	} else {
		return std::nullopt;
	}
	if (text.size() < length) return std::nullopt;
	for (std::size_t i = 1; i < length; ++i) {
		const auto c = static_cast<unsigned char>(text[i]);
		if (!in_range(c, low, high)) return std::nullopt;
		low = 0x80;
		high = 0xBF;
		code = static_cast<char32_t>((code << 6) | static_cast<char32_t>(c & 0x3F));
	}
	return Decoded{ code, length };
}

}

bool is_ecmascript_space(char32_t c) {
	switch (c) {
	case 0x0009: case 0x000A: case 0x000B: case 0x000C: case 0x000D: case 0x0020:
	case 0x00A0: case 0x1680: case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000: case 0xFEFF:
		return true;
	default:
		return c >= 0x2000 && c <= 0x200A;
	}
}

bool is_ecmascript_blank(std::string_view utf8) {
	for (std::size_t at = 0; at < utf8.size();) {
		const auto decoded = decode_bmp(utf8.substr(at));
		if (!decoded || !is_ecmascript_space(decoded->code)) return false;
		at += decoded->length;
	}
	return true;
}

bool is_ecmascript_blank(std::wstring_view wide) {
	for (const wchar_t c : wide) {
		if (!is_ecmascript_space(static_cast<char32_t>(c))) return false;
	}
	return true;
}

}
