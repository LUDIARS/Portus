// Domain: web-source
#include "portus/web/charset/decode.hpp"

#include <algorithm>
#include <cstddef>

#include "portus/text.hpp"

#include "web/charset/japanese.hpp"
#include "web/charset/tables.hpp"
#include "portus/web/text/utf8.hpp"

namespace portus::web::charset {

namespace {

const LabelView* find_label(std::string_view name) {
	const LabelView* end = kLabels + kLabelCount;
	const LabelView* found = std::lower_bound(kLabels, end, name, [](const LabelView& label, std::string_view wanted) { return label.name < wanted; });
	return found != end && found->name == name ? found : nullptr;
}

std::string decode_single_byte(std::string_view bytes, std::size_t table) {
	std::string out;
	for (const char c : bytes) {
		const auto value = static_cast<unsigned char>(c);
		if (value < 0x80) out += c;
		else js::append_utf8(out, kSingleByteTables[table][value - 0x80]);
	}
	return out;
}

std::string decode_utf16(std::string_view bytes, bool big_endian) {
	const std::size_t units = bytes.size() / 2;
	const auto unit = [&](std::size_t index) {
		const auto first = static_cast<unsigned char>(bytes[index * 2]);
		const auto second = static_cast<unsigned char>(bytes[index * 2 + 1]);
		return static_cast<char32_t>(big_endian ? first << 8 | second : second << 8 | first);
	};
	std::string out;
	for (std::size_t i = 0; i < units; ++i) {
		const char32_t high = unit(i);
		if (i == 0 && high == 0xFEFF) continue;		//先頭の BOM は落とす
		const bool is_high = high >= 0xD800 && high <= 0xDBFF;
		if (is_high && i + 1 < units && unit(i + 1) >= 0xDC00 && unit(i + 1) <= 0xDFFF) {
			js::append_utf8(out, 0x10000 + ((high - 0xD800) << 10) + (unit(++i) - 0xDC00));
		} else {
			js::append_utf8(out, high);
		}
	}
	const bool ends_in_high = units > 0 && unit(units - 1) >= 0xD800 && unit(units - 1) <= 0xDBFF;
	if (bytes.size() % 2 != 0 && !ends_in_high) js::append_utf8(out, kReplacement);
	return out;
}

}

std::optional<std::string> decode(std::string_view bytes, std::string_view label) {
	const LabelView* found = find_label(label);
	if (!found) return std::nullopt;
	switch (found->encoding) {
	case Encoding::utf8: return portus::utf8_decode_lossy(bytes);
	case Encoding::utf16le: return decode_utf16(bytes, false);
	case Encoding::utf16be: return decode_utf16(bytes, true);
	case Encoding::shift_jis: return decode_shift_jis(bytes);
	case Encoding::euc_jp: return decode_euc_jp(bytes);
	case Encoding::iso2022_jp: return decode_iso2022_jp(bytes);
	case Encoding::single_byte: break;
	}
	return decode_single_byte(bytes, found->table);
}

}
