// Domain: web-source
#include "portus/web/text/utf8.hpp"

#include "portus/text.hpp"

namespace portus::web::js {

namespace {

constexpr char32_t kReplacement = 0xFFFD;
constexpr char32_t kLastCodePoint = 0x10FFFF;

bool is_surrogate(char32_t code_point) {
	return code_point >= 0xD800 && code_point <= 0xDFFF;
}

char continuation(char32_t code_point, int shift) {
	return static_cast<char>(0x80 | ((code_point >> shift) & 0x3F));
}

}

void append_utf8(std::string& out, char32_t code_point) {
	if (is_surrogate(code_point) || code_point > kLastCodePoint) code_point = kReplacement;
	if (code_point < 0x80) {
		out += static_cast<char>(code_point);
	} else if (code_point < 0x800) {
		out += static_cast<char>(0xC0 | (code_point >> 6));
		out += continuation(code_point, 0);
	} else if (code_point < 0x10000) {
		out += static_cast<char>(0xE0 | (code_point >> 12));
		out += continuation(code_point, 6);
		out += continuation(code_point, 0);
	} else {
		out += static_cast<char>(0xF0 | (code_point >> 18));
		out += continuation(code_point, 12);
		out += continuation(code_point, 6);
		out += continuation(code_point, 0);
	}
}

DecodedChar char_at(std::string_view text, std::size_t at) {
	const auto byte = [&](std::size_t offset) { return at + offset < text.size() ? static_cast<unsigned char>(text[at + offset]) : 0U; };
	const char32_t lead = byte(0);
	if (lead < 0x80) return { lead, 1 };
	const std::size_t bytes = lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
	char32_t code_point = lead & (0xFFU >> (bytes + 1));
	for (std::size_t i = 1; i < bytes; ++i) code_point = (code_point << 6) | (byte(i) & 0x3F);
	return { code_point, bytes };
}

std::size_t whitespace_at(std::string_view text, std::size_t at) {
	if (at >= text.size()) return 0;
	const DecodedChar found = char_at(text, at);
	return portus::is_ecma_whitespace(found.code_point) ? found.bytes : 0;
}

std::string single_spaced(std::string_view text) {
	std::string out;
	bool after_space = false;
	for (std::size_t at = 0; at < text.size();) {
		const std::size_t space = whitespace_at(text, at);
		const std::size_t bytes = space > 0 ? space : char_at(text, at).bytes;
		if (space == 0) out.append(text.substr(at, bytes));
		else if (!after_space) out += ' ';
		after_space = space > 0;
		at += bytes;
	}
	return out;
}

std::string collapse_whitespace(std::string_view text) {
	std::string out;
	bool pending = false;
	for (std::size_t at = 0; at < text.size();) {
		if (const std::size_t space = whitespace_at(text, at)) {
			pending = !out.empty();
			at += space;
			continue;
		}
		if (pending) out += ' ';
		pending = false;
		const std::size_t bytes = char_at(text, at).bytes;
		out.append(text.substr(at, bytes));
		at += bytes;
	}
	return out;
}

}
