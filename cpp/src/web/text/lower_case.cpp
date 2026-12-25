// Domain: web-source
#include "portus/web/text/lower_case.hpp"

#include <algorithm>
#include <span>

#include "web/text/lower_case_table.hpp"
#include "portus/web/text/utf8.hpp"

namespace portus::web::js {

namespace {

constexpr char32_t kDottedCapitalI = 0x130;		//小文字にすると i と結合文字の点の 2 文字
constexpr char32_t kCombiningDot = 0x307;

}

char32_t to_lower_case(char32_t code_point) {
	const std::span runs(kLowerCaseRuns, kLowerCaseRunCount);
	const auto run = std::ranges::lower_bound(runs, code_point, {}, [](const LowerCaseRun& one) { return static_cast<char32_t>(one.last); });
	if (run == runs.end() || code_point < run->first || (code_point - run->first) % run->step != 0) return code_point;
	return static_cast<char32_t>(static_cast<std::int64_t>(code_point) + run->delta);
}

std::string to_lower_case(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (std::size_t at = 0; at < text.size();) {
		const DecodedChar found = char_at(text, at);
		at += found.bytes;
		if (found.code_point == kDottedCapitalI) {
			out += 'i';
			append_utf8(out, kCombiningDot);
		} else {
			append_utf8(out, to_lower_case(found.code_point));
		}
	}
	return out;
}

}
