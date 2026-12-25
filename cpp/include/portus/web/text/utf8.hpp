// Domain: web-source
#pragma once
//UTF-8 の文字の書き出しと読み取り
#include <cstddef>
#include <string>
#include <string_view>

namespace portus::web::js {

//Unicode の番号を UTF-8 で書き足す。サロゲートと範囲の外は U+FFFD
void append_utf8(std::string& out, char32_t code_point);

struct DecodedChar {
	char32_t code_point = 0;
	std::size_t bytes = 1;
};

//妥当な UTF-8 の、at から始まる 1 文字
[[nodiscard]] DecodedChar char_at(std::string_view text, std::size_t at);

//at にある ECMAScript の空白 (正規表現の \s) のバイト数。空白でなければ 0
[[nodiscard]] std::size_t whitespace_at(std::string_view text, std::size_t at);

//text.replace(/\s+/g, ' ')
[[nodiscard]] std::string single_spaced(std::string_view text);
//text.replace(/\s+/g, ' ').trim()
[[nodiscard]] std::string collapse_whitespace(std::string_view text);

}
