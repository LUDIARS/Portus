// Domain: web-source
#include "web/charset/japanese.hpp"

#include <cstddef>

#include "web/charset/tables.hpp"
#include "portus/web/text/utf8.hpp"

namespace portus::web::charset {

namespace {

constexpr unsigned kHalfKatakanaOffset = 0xFF61 - 0xA1;		//半角カナ。0xA1〜0xDF が U+FF61〜U+FF9F
constexpr unsigned kEucFirst = 0xA1;
constexpr unsigned kEucLast = 0xFE;
constexpr unsigned kEucHalfKatakana = 0x8E;
constexpr unsigned kEucJis0212 = 0x8F;

unsigned byte_at(std::string_view bytes, std::size_t at) {
	return static_cast<unsigned char>(bytes[at]);
}

bool between(unsigned value, unsigned first, unsigned last) {
	return value >= first && value <= last;
}

char32_t jis_char(std::size_t row, std::size_t cell) {
	return row < kJisRowCount && cell < kJisCellCount ? kJisRows[row][cell] : kReplacement;
}

//Shift_JIS の 2 バイト。外字の領域 (F040〜F9FC) は私用領域の文字に順に当てる
char32_t shift_jis_char(unsigned lead, unsigned trail) {
	constexpr unsigned kTrailsPerLead = 188;
	constexpr unsigned kPrivateFirstLead = 0xF0;
	constexpr unsigned kPrivateLastLead = 0xF9;
	if (!between(trail, 0x40, 0x7E) && !between(trail, 0x80, 0xFC)) return kReplacement;
	const unsigned offset = trail - (trail < 0x7F ? 0x40 : 0x41);
	if (between(lead, kPrivateFirstLead, kPrivateLastLead)) return 0xE000 + (lead - kPrivateFirstLead) * kTrailsPerLead + offset;
	const std::size_t pointer = std::size_t{ lead - (lead < 0xA0 ? 0x81 : 0xC1) } * kTrailsPerLead + offset;
	return jis_char(pointer / kJisCellCount, pointer % kJisCellCount);
}

}

std::string decode_shift_jis(std::string_view bytes) {
	std::string out;
	for (std::size_t i = 0; i < bytes.size(); ++i) {
		const unsigned lead = byte_at(bytes, i);
		if (lead < 0x80) {
			out += bytes[i];
		} else if (between(lead, 0xA1, 0xDF)) {
			js::append_utf8(out, lead + kHalfKatakanaOffset);
		} else if ((between(lead, 0x81, 0x9F) || between(lead, 0xE0, 0xFC)) && i + 1 < bytes.size()) {
			const unsigned trail = byte_at(bytes, i + 1);
			const char32_t found = shift_jis_char(lead, trail);
			js::append_utf8(out, found);
			//組にならなかった ASCII は、次の文字として読み直す
			if (found != kReplacement || trail >= 0x80) ++i;
		} else {
			js::append_utf8(out, kReplacement);
		}
	}
	return out;
}

std::string decode_euc_jp(std::string_view bytes) {
	std::string out;
	for (std::size_t i = 0; i < bytes.size(); ++i) {
		const unsigned lead = byte_at(bytes, i);
		const unsigned trail = i + 1 < bytes.size() ? byte_at(bytes, i + 1) : 0;
		if (lead < 0x80) {
			out += bytes[i];
		} else if (lead == kEucHalfKatakana && between(trail, 0xA1, 0xDF)) {
			js::append_utf8(out, trail + kHalfKatakanaOffset);
			++i;
		} else if (between(lead, kEucFirst, kEucLast) && between(trail, kEucFirst, kEucLast)) {
			js::append_utf8(out, jis_char(lead - kEucFirst, trail - kEucFirst));
			++i;
		} else if (lead == kEucJis0212 && between(trail, kEucFirst, kEucLast) && i + 2 < bytes.size() && between(byte_at(bytes, i + 2), kEucFirst, kEucLast)) {
			js::append_utf8(out, kReplacement);		//補助漢字は表を持たない
			i += 2;
		} else {
			js::append_utf8(out, kReplacement);
		}
	}
	return out;
}

std::string decode_iso2022_jp(std::string_view bytes) {
	enum class Set { ascii, roman, katakana, jis };
	struct EscapeView {
		std::string_view sequence;
		Set set;
	};
	constexpr EscapeView kEscapes[] = {
		{ "\x1b(B", Set::ascii }, { "\x1b(J", Set::roman }, { "\x1b(I", Set::katakana }, { "\x1b$@", Set::jis }, { "\x1b$B", Set::jis },
	};
	std::string out;
	Set set = Set::ascii;
	bool after_escape = false;		//切り替えの直後にまた切り替えるのは誤り
	for (std::size_t i = 0; i < bytes.size(); ++i) {
		const unsigned lead = byte_at(bytes, i);
		if (lead == 0x1B) {
			const std::string_view rest = bytes.substr(i, 3);
			const EscapeView* found = nullptr;
			for (const EscapeView& escape : kEscapes) found = rest == escape.sequence ? &escape : found;
			if (found) {
				if (after_escape) js::append_utf8(out, kReplacement);
				after_escape = true;
				set = found->set;
				i += found->sequence.size() - 1;
			} else {
				js::append_utf8(out, kReplacement);
			}
			continue;
		}
		after_escape = false;
		if (lead == '\n') set = Set::ascii;		//行の終わりで戻る (Node 版と同じ)
		if (lead >= 0x80) {
			js::append_utf8(out, kReplacement);
		} else if (lead < 0x21 || lead == 0x7F || set == Set::ascii) {
			out += bytes[i];
		} else if (set == Set::roman) {
			js::append_utf8(out, lead == 0x5C ? 0xA5 : lead == 0x7E ? 0x203E : lead);
		} else if (set == Set::katakana) {
			js::append_utf8(out, lead <= 0x5F ? lead + 0x80 + kHalfKatakanaOffset : kReplacement);
		} else if (i + 1 < bytes.size() && between(byte_at(bytes, i + 1), 0x21, 0x7E)) {
			js::append_utf8(out, jis_char(lead - 0x21, byte_at(bytes, ++i) - 0x21));
		} else {
			js::append_utf8(out, kReplacement);
		}
	}
	return out;
}

}
