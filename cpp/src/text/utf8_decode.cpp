// Domain: foundation-runtime
#include "portus/text.hpp"

#include <lorica/checked_size.hpp>

#include <stdexcept>

namespace portus {

namespace {

constexpr char32_t kReplacement = 0xFFFD;

//WHATWG Encoding §4.1 の UTF-8 decoder。符号位置ごとに emit を呼び、不正な最大部分列ごとに U+FFFD を 1 つ渡す
template <class Emit>
void decode_utf8(std::string_view bytes, Emit&& emit) {
	char32_t code_point = 0;
	int needed = 0;
	int seen = 0;
	unsigned lower = 0x80;
	unsigned upper = 0xBF;
	std::size_t i = 0;
	while (i < bytes.size()) {
		const unsigned byte = static_cast<unsigned char>(bytes[i]);
		if (needed == 0) {
			++i;
			if (byte <= 0x7F) {
				emit(static_cast<char32_t>(byte));
			} else if (byte >= 0xC2 && byte <= 0xDF) {
				needed = 1;
				code_point = static_cast<char32_t>(byte & 0x1F);
			} else if (byte >= 0xE0 && byte <= 0xEF) {
				if (byte == 0xE0) lower = 0xA0;
				if (byte == 0xED) upper = 0x9F;
				needed = 2;
				code_point = static_cast<char32_t>(byte & 0x0F);
			} else if (byte >= 0xF0 && byte <= 0xF4) {
				if (byte == 0xF0) lower = 0x90;
				if (byte == 0xF4) upper = 0x8F;
				needed = 3;
				code_point = static_cast<char32_t>(byte & 0x07);
			} else {
				emit(kReplacement);
			}
			continue;
		}
		if (byte < lower || byte > upper) {
			//途中で途切れた列を 1 つの U+FFFD にし、このバイトは先頭として読み直す (i を進めない)
			code_point = 0;
			needed = 0;
			seen = 0;
			lower = 0x80;
			upper = 0xBF;
			emit(kReplacement);
			continue;
		}
		++i;
		lower = 0x80;
		upper = 0xBF;
		code_point = static_cast<char32_t>((code_point << 6) | (byte & 0x3F));
		if (++seen == needed) {
			emit(code_point);
			code_point = 0;
			needed = 0;
			seen = 0;
		}
	}
	if (needed != 0) emit(kReplacement);
}

void append_utf8(std::string& out, char32_t cp) {
	if (cp < 0x80) {
		out.push_back(static_cast<char>(cp));
	} else if (cp < 0x800) {
		out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	} else if (cp < 0x10000) {
		out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	} else {
		out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
		out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
	}
}

constexpr std::string_view kBom = "\xEF\xBB\xBF";

}

std::string utf8_decode_lossy(std::string_view bytes, bool strip_bom) {
	if (strip_bom && bytes.substr(0, kBom.size()) == kBom) bytes.remove_prefix(kBom.size());
	//不正な 1 バイトは 3 バイトの U+FFFD になる。最悪の出力長が表せない入力は先に断る
	if (!lorica::checked_multiply(bytes.size(), std::size_t{3})) throw std::length_error("utf8_decode_lossy: input too large");
	std::string out;
	out.reserve(bytes.size());
	decode_utf8(bytes, [&out](char32_t cp) { append_utf8(out, cp); });
	return out;
}

std::size_t utf16_length(std::string_view utf8) {
	std::size_t units = 0;
	decode_utf8(utf8, [&units](char32_t cp) { units += cp >= 0x10000 ? std::size_t{2} : std::size_t{1}; });
	return units;
}

}
