// Domain: foundation-runtime
#include "portus/text.hpp"

#include <bit>
#include <charconv>
#include <limits>
#include <system_error>

namespace portus {

namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();
//double の最大値は 2^1024 未満。これより多くのビットを持つ整数は必ず無限大になるので、桁を読まずに決める (変換の手間に上限を置く)
constexpr std::size_t kMaxSignificantBits = 1024;
//指数の桁は向きの判定にだけ使う。これ以上は何桁あっても同じ結果になる (仮数の桁数より十分大きければよい)
constexpr std::int64_t kExponentCap = 100000000000000000;

bool is_decimal_digit(char c) {
	return c >= '0' && c <= '9';
}

//基数 2・8・16 の 1 桁の値。その基数の桁でなければ -1
int radix_digit(char c, int radix) {
	int value = -1;
	if (c >= '0' && c <= '9') value = c - '0';
	else if (c >= 'a' && c <= 'f') value = c - 'a' + 10;
	else if (c >= 'A' && c <= 'F') value = c - 'A' + 10;
	return value < radix ? value : -1;
}

//"0x" "0o" "0b" (大文字も可) の基数。前置きが無ければ 0
int prefixed_radix(std::string_view s) {
	if (s.size() < 2 || s[0] != '0') return 0;
	switch (s[1]) {
	case 'x': case 'X': return 16;
	case 'o': case 'O': return 8;
	case 'b': case 'B': return 2;
	default: return 0;
	}
}

int bits_per_digit(int radix) {
	return radix == 16 ? 4 : radix == 8 ? 3 : 1;
}

//2 進・8 進の桁を 16 進の桁に並べ直す (どちらも 2 のべきなので値は変わらない)。桁数は呼び出し側で上限内に絞ってある
std::string to_hex_digits(std::string_view digits, int radix) {
	const int width = bits_per_digit(radix);
	std::string bits;
	for (const char c : digits) {
		const int value = radix_digit(c, radix);
		for (int b = width - 1; b >= 0; --b) bits.push_back(((value >> b) & 1) != 0 ? '1' : '0');
	}
	bits.insert(0, (4 - bits.size() % 4) % 4, '0');
	static const char* const kHex = "0123456789abcdef";
	std::string hex;
	for (std::size_t i = 0; i < bits.size(); i += 4) {
		int nibble = 0;
		for (std::size_t k = 0; k < 4; ++k) nibble = nibble * 2 + (bits[i + k] - '0');
		hex.push_back(kHex[nibble]);
	}
	return hex;
}

//0x / 0o / 0b の後ろの桁。丸めは 16 進の from_chars (最近接偶数) に任せる
std::optional<double> parse_radix_integer(std::string_view digits, int radix) {
	if (digits.empty()) return std::nullopt;
	for (const char c : digits) {
		if (radix_digit(c, radix) < 0) return std::nullopt;
	}
	const std::size_t first = digits.find_first_not_of('0');
	if (first == std::string_view::npos) return 0.0;
	digits.remove_prefix(first);

	const int width = bits_per_digit(radix);
	if (digits.size() > kMaxSignificantBits / static_cast<std::size_t>(width) + 1) return kInfinity;
	const std::size_t bits = (digits.size() - 1) * static_cast<std::size_t>(width)
		+ static_cast<std::size_t>(std::bit_width(static_cast<unsigned>(radix_digit(digits[0], radix))));
	if (bits > kMaxSignificantBits) return kInfinity;

	const std::string hex = radix == 16 ? std::string(digits) : to_hex_digits(digits, radix);
	double value = 0;
	const auto result = std::from_chars(hex.data(), hex.data() + hex.size(), value, std::chars_format::hex);
	if (result.ec == std::errc::result_out_of_range) return kInfinity;	//2^1024 へ丸め上がった
	if (result.ec != std::errc() || result.ptr != hex.data() + hex.size()) return std::nullopt;
	return value;
}

//10 進の各部分。from_chars が桁あふれを返したときの向きを決めるのに使う
struct DecimalParts {
	std::string_view int_digits;
	std::string_view frac_digits;
	std::int64_t exponent = 0;	//±kExponentCap で頭打ち
};

//[0-9]+ ('.' [0-9]*)? 指数? か '.' [0-9]+ 指数? を読む。形が違えば nullopt
std::optional<DecimalParts> split_decimal(std::string_view s) {
	DecimalParts parts;
	std::size_t pos = 0;
	while (pos < s.size() && is_decimal_digit(s[pos])) ++pos;
	parts.int_digits = s.substr(0, pos);
	if (pos < s.size() && s[pos] == '.') {
		const std::size_t begin = ++pos;
		while (pos < s.size() && is_decimal_digit(s[pos])) ++pos;
		parts.frac_digits = s.substr(begin, pos - begin);
	}
	if (parts.int_digits.empty() && parts.frac_digits.empty()) return std::nullopt;
	if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
		++pos;
		bool negative = false;
		if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) negative = s[pos++] == '-';
		const std::size_t begin = pos;
		for (; pos < s.size() && is_decimal_digit(s[pos]); ++pos) {
			if (parts.exponent < kExponentCap) parts.exponent = parts.exponent * 10 + (s[pos] - '0');
		}
		if (pos == begin) return std::nullopt;
		if (negative) parts.exponent = -parts.exponent;
	}
	if (pos != s.size()) return std::nullopt;
	return parts;
}

//最上位の 0 でない桁の位 (10 の何乗か) と指数の和が 0 以上なら上 (無限大) へ、負なら下 (0) へあふれた
bool overflows_upward(const DecimalParts& parts) {
	std::int64_t magnitude = 0;
	const std::size_t lead = parts.int_digits.find_first_not_of('0');
	if (lead != std::string_view::npos) {
		magnitude = static_cast<std::int64_t>(parts.int_digits.size() - 1 - lead);
	} else {
		const std::size_t frac_lead = parts.frac_digits.find_first_not_of('0');
		if (frac_lead == std::string_view::npos) return false;
		magnitude = -static_cast<std::int64_t>(frac_lead + 1);
	}
	return magnitude + parts.exponent >= 0;
}

std::optional<double> parse_decimal(std::string_view s) {
	bool negative = false;
	std::string_view body = s;
	if (body[0] == '+' || body[0] == '-') {
		negative = body[0] == '-';
		body.remove_prefix(1);
	}
	if (body == "Infinity") return negative ? -kInfinity : kInfinity;
	const auto parts = split_decimal(body);
	if (!parts) return std::nullopt;

	//from_chars は先頭の '+' を受けないので、符号は後で付ける
	double value = 0;
	const auto result = std::from_chars(body.data(), body.data() + body.size(), value, std::chars_format::general);
	if (result.ec == std::errc::result_out_of_range) {
		value = overflows_upward(*parts) ? kInfinity : 0.0;
	} else if (result.ec != std::errc() || result.ptr != body.data() + body.size()) {
		return std::nullopt;
	}
	return negative ? -value : value;
}

}

std::optional<double> js_number(std::string_view text) {
	const std::string_view s = ecma_trim(text);
	if (s.empty()) return 0.0;
	if (const int radix = prefixed_radix(s)) return parse_radix_integer(s.substr(2), radix);
	return parse_decimal(s);
}

}
