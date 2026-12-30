// Domain: foundation-runtime
#include "json_number.hpp"
#include "read_float.hpp"

#include <charconv>
#include <cstddef>
#include <limits>
#include <system_error>

//JSON の数値の字句を double にする。strtod はロケールの小数点に従うので直接は使わない (read_float.hpp)
namespace portus::detail {

namespace {

//位と指数を数えるときの飽和値。入力の長さで決まる位と足しても溢れず、double の範囲 (10 の ±400 乗ほど) を十分に超える
constexpr long long kOrderSaturation = 1000000000000LL;

constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

constexpr long long saturated(std::size_t n) noexcept {
	return n < static_cast<std::size_t>(kOrderSaturation) ? static_cast<long long>(n) : kOrderSaturation;
}

//範囲外と判定された字句の絶対値が 1 以上か。1 以上なら溢れ (±Infinity)、1 未満なら 0 への下溢れ (±0)
//  最初の 0 でない桁の位 (1 の位を 0) と指数の和の符号で決まる。字句は JSON の文法を通ったもの
bool magnitude_at_least_one(std::string_view literal) {
	std::size_t i = !literal.empty() && literal[0] == '-' ? 1 : 0;
	const std::size_t integer_start = i;
	while (i < literal.size() && is_digit(literal[i])) ++i;
	const std::size_t integer_end = i;

	long long order = 0;
	bool nonzero = false;
	for (std::size_t k = integer_start; k < integer_end && !nonzero; ++k) {
		if (literal[k] == '0') continue;
		order = saturated(integer_end - k - 1);
		nonzero = true;
	}
	if (i < literal.size() && literal[i] == '.') {
		++i;
		const std::size_t fraction_start = i;
		for (; i < literal.size() && is_digit(literal[i]); ++i) {
			if (nonzero || literal[i] == '0') continue;
			order = -saturated(i - fraction_start + 1);
			nonzero = true;
		}
	}
	if (!nonzero) return false;	//0 は範囲外にならないが、念のため ±0 側に倒す

	long long exponent = 0;
	if (i < literal.size() && (literal[i] == 'e' || literal[i] == 'E')) {
		++i;
		const bool negative = i < literal.size() && literal[i] == '-';
		if (i < literal.size() && (literal[i] == '+' || literal[i] == '-')) ++i;
		for (; i < literal.size() && is_digit(literal[i]); ++i) {
			if (exponent < kOrderSaturation) exponent = exponent * 10 + (literal[i] - '0');
		}
		if (negative) exponent = -exponent;
	}
	return order + exponent >= 0;
}

}

std::optional<double> read_json_number(std::string_view literal) {
	if (literal.empty()) return std::nullopt;
	const char* const last = literal.data() + literal.size();
	double value = 0;
	//既定の書式 (general) は先頭の '-' と、指数の e・E と符号を受ける。'+' の先頭や空白は受けない (JSON の文法も受けない)
	const std::from_chars_result read = read_float(literal, value, std::chars_format::general);
	if (read.ptr != last) return std::nullopt;
	if (read.ec == std::errc()) return value;
	if (read.ec != std::errc::result_out_of_range) return std::nullopt;
	//範囲外のとき from_chars は値を書かないので、JSON.parse (strtod と同じ) の結果をここで決める
	const double magnitude = magnitude_at_least_one(literal) ? std::numeric_limits<double>::infinity() : 0.0;
	return literal.front() == '-' ? -magnitude : magnitude;
}

}
