// Domain: observability
//Vestigium の msg の整形: UTF-8 として整え、64KiB を超えたら切り詰める (Vestigium の jsonl.ts の truncate と同じ結果)
#include "portus/vestigium.hpp"

#include <lorica/checked_size.hpp>

#include <algorithm>
#include <limits>
#include <string>

namespace portus {

namespace {

constexpr std::string_view kReplacement = "\xEF\xBF\xBD";	//U+FFFD
constexpr std::string_view kEllipsis = "\xE2\x80\xA6";		//U+2026

//先頭の 1 単位: 正しい UTF-8 の 1 文字か、WHATWG の復号器が U+FFFD 1 つにする不正な並び (最大の部分列)
struct Utf8Unit {
	std::size_t length;
	bool valid;
};

bool in_range(unsigned char c, unsigned char low, unsigned char high) { return c >= low && c <= high; }

Utf8Unit next_unit(std::string_view text, std::size_t at) {
	const auto lead = static_cast<unsigned char>(text[at]);
	if (lead < 0x80) return { 1, true };

	std::size_t needed = 0;
	unsigned char low = 0x80;
	unsigned char high = 0xBF;
	if (in_range(lead, 0xC2, 0xDF)) {
		needed = 1;
	} else if (in_range(lead, 0xE0, 0xEF)) {
		needed = 2;
		if (lead == 0xE0) low = 0xA0;
		if (lead == 0xED) high = 0x9F;
	} else if (in_range(lead, 0xF0, 0xF4)) {
		needed = 3;
		if (lead == 0xF0) low = 0x90;
		if (lead == 0xF4) high = 0x8F;
	} else {
		return { 1, false };
	}

	std::size_t length = 1;
	for (std::size_t i = 0; i < needed; ++i) {
		const std::size_t index = at + length;
		if (index >= text.size()) return { length, false };
		const auto c = static_cast<unsigned char>(text[index]);
		if (!in_range(c, low, high)) return { length, false };
		low = 0x80;
		high = 0xBF;
		++length;
	}
	return { length, true };
}

//整えた後のバイト数 (不正な並びは U+FFFD の 3 バイトとして数える)
std::size_t output_bytes(const Utf8Unit& unit) { return unit.valid ? unit.length : kReplacement.size(); }

void append_unit(std::string& out, std::string_view text, std::size_t at, const Utf8Unit& unit) {
	if (unit.valid) out.append(text.substr(at, unit.length));
	else out.append(kReplacement);
}

}

std::string truncate_vestigium_message(std::string_view msg) {
	std::size_t total = 0;
	bool well_formed = true;
	for (std::size_t at = 0; at < msg.size();) {
		const Utf8Unit unit = next_unit(msg, at);
		//msg は既にメモリにあるので 3 倍しても size_t は溢れないが、長さの計算は検査付きで行う
		const auto sum = lorica::checked_add(total, output_bytes(unit));
		total = sum ? *sum : std::numeric_limits<std::size_t>::max();
		well_formed = well_formed && unit.valid;
		at += unit.length;
	}
	if (total <= kVestigiumMaxMessageBytes && well_formed) return std::string(msg);

	std::string out;
	out.reserve(std::min(total, kVestigiumMaxMessageBytes) + 64);
	std::size_t used = 0;
	for (std::size_t at = 0; at < msg.size();) {
		const Utf8Unit unit = next_unit(msg, at);
		const std::size_t bytes = output_bytes(unit);
		if (total > kVestigiumMaxMessageBytes && bytes > kVestigiumKeptMessageBytes - used) {
			//残す範囲の途中で切れた文字は、Buffer#toString と同じく U+FFFD 1 つになる
			if (used < kVestigiumKeptMessageBytes) out.append(kReplacement);
			break;
		}
		append_unit(out, msg, at, unit);
		used += bytes;
		at += unit.length;
	}
	if (total <= kVestigiumMaxMessageBytes) return out;

	out.append(kEllipsis);
	out.append("(truncated ");
	out.append(std::to_string(total - kVestigiumKeptMessageBytes));
	out.append(")");
	return out;
}

}
