// Domain: web-source
#include "portus/web/net/host_name.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "portus/util.hpp"

#include "portus/web/text/utf8.hpp"

namespace portus::web::net {

namespace {

constexpr std::string_view kAcePrefix = "xn--";
constexpr std::size_t kMaxLabelChars = 63;

bool in_range(char32_t value, char32_t first, char32_t last) {
	return value >= first && value <= last;
}

//見えない文字。名前からは消える
bool is_ignored(char32_t code_point) {
	return code_point == 0xAD || code_point == 0x200B || code_point == 0x2060 || in_range(code_point, 0xFE00, 0xFE0F) || code_point == 0xFEFF;
}

bool is_dot(char32_t code_point) {
	return code_point == '.' || code_point == 0x3002 || code_point == 0xFF0E || code_point == 0xFF61;
}

char32_t fold(char32_t code_point) {
	if (in_range(code_point, 0xFF01, 0xFF5E)) code_point -= 0xFEE0;		//全角の英数字
	const bool is_upper = in_range(code_point, 'A', 'Z') || (in_range(code_point, 0xC0, 0xDE) && code_point != 0xD7)
		|| in_range(code_point, 0x391, 0x3A9) || in_range(code_point, 0x410, 0x42F);
	return is_upper ? code_point + 0x20 : code_point;
}

//RFC 3492 の 6.1
std::uint32_t adapt_bias(std::uint32_t delta, std::uint32_t count, bool first) {
	constexpr std::uint32_t kBase = 36, kSpan = 35, kSkew = 38, kDamp = 700, kMaxThreshold = 26;
	delta = first ? delta / kDamp : delta / 2;
	delta += delta / count;
	std::uint32_t k = 0;
	for (; delta > kSpan * kMaxThreshold / 2; k += kBase) delta /= kSpan;
	return k + (kSpan + 1) * delta / (delta + kSkew);
}

void append_variable_length(std::string& out, std::uint32_t value, std::uint32_t bias) {
	constexpr std::uint32_t kBase = 36;
	const auto digit = [](std::uint32_t d) { return static_cast<char>(d < 26 ? 'a' + d : '0' + (d - 26)); };
	for (std::uint32_t k = kBase;; k += kBase) {
		const std::uint32_t threshold = k <= bias ? 1 : std::min<std::uint32_t>(k - bias, 26);
		if (value < threshold) break;
		out += digit(threshold + (value - threshold) % (kBase - threshold));
		value = (value - threshold) / (kBase - threshold);
	}
	out += digit(value);
}

//RFC 3492 の 6.3。label は 63 文字までなので、途中の計算は 32 ビットに収まる
std::string punycode(const std::vector<char32_t>& label) {
	std::string out;
	std::uint32_t basic = 0;
	for (const char32_t code_point : label) {
		if (code_point >= 0x80) continue;
		out += static_cast<char>(code_point);
		++basic;
	}
	if (basic > 0) out += '-';
	std::uint32_t handled = basic;
	std::uint32_t delta = 0;
	std::uint32_t bias = 72;
	for (char32_t next = 0x80; handled < label.size(); ++next, ++delta) {
		char32_t smallest = 0x10FFFF;
		for (const char32_t code_point : label) {
			if (code_point >= next) smallest = std::min(smallest, code_point);
		}
		delta += static_cast<std::uint32_t>(smallest - next) * (handled + 1);
		next = smallest;
		for (const char32_t code_point : label) {
			if (code_point < next) ++delta;
			if (code_point != next) continue;
			append_variable_length(out, delta, bias);
			bias = adapt_bias(delta, handled + 1, handled == basic);
			delta = 0;
			++handled;
		}
	}
	return out;
}

std::optional<std::string> ascii_label(const std::vector<char32_t>& label) {
	if (label.size() > kMaxLabelChars) return std::nullopt;
	if (std::ranges::all_of(label, [](char32_t c) { return c < 0x80; })) {
		std::string ascii;
		for (const char32_t c : label) ascii.push_back(static_cast<char>(c));
		return ascii;
	}
	const std::string encoded = std::string(kAcePrefix) + punycode(label);
	return encoded.size() <= kMaxLabelChars ? std::optional(encoded) : std::nullopt;
}

}

std::optional<std::string> ascii_host_name(std::string_view host) {
	if (std::ranges::all_of(host, [](char c) { return static_cast<unsigned char>(c) < 0x80; })) return portus::to_lower(host);
	if (!portus::utf8_valid(host)) return std::nullopt;
	std::string out;
	std::vector<char32_t> label;
	const auto finish_label = [&] {
		const std::optional<std::string> encoded = ascii_label(label);
		if (encoded) out += *encoded;
		label.clear();
		return encoded.has_value();
	};
	for (std::size_t at = 0; at < host.size();) {
		const js::DecodedChar found = js::char_at(host, at);
		at += found.bytes;
		if (is_dot(found.code_point)) {
			if (!finish_label()) return std::nullopt;
			out += '.';
		} else if (found.code_point >= 0x80 && found.code_point < 0xA0) {
			return std::nullopt;
		} else if (js::whitespace_at(host, at - found.bytes) > 0 || found.code_point == 0xFFFD) {
			return std::nullopt;
		} else if (!is_ignored(found.code_point)) {
			label.push_back(fold(found.code_point));
		}
	}
	return finish_label() ? std::optional(out) : std::nullopt;
}

}
