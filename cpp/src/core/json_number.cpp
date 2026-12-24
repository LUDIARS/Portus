// Domain: foundation-runtime
#include "json_number.hpp"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <system_error>

namespace portus::detail {

namespace {

//2^53 未満の整数は double で正確に表せ、最短の往復表記がそのまま 10 進の全桁になる
constexpr double kExactIntegerLimit = 9007199254740992.0;

//ECMA-262 Number::toString の場合分けの境目。value = 0.d1d2...dk × 10^n として
//  n <= 21 なら指数を使わず、-6 < n <= 0 なら 0.000ddd の形にする
constexpr int kMaxPlainPoint = 21;
constexpr int kMinPlainPoint = -6;

//to_chars の科学表記の最長は 24 文字 ("-2.2250738585072014e-308")。余裕を持たせる
constexpr std::size_t kTextCapacity = 64;
constexpr std::size_t kDigitCapacity = 32;

//最短の往復表記。digits は先頭の 0 も小数点も持たない k 桁、point は ECMAScript の n
struct ShortestDigits {
	char digits[kDigitCapacity] = {};
	std::size_t count = 0;
	int point = 0;
};

[[noreturn]] void fail_format() {
	throw std::length_error("json: number formatting overflowed its buffer");
}

//正の有限値を、std::to_chars の最短表記 (同じ桁数なら値に最も近いもの、それでも並べば偶数) で桁と指数に分ける
//  ECMAScript も「k を最小に、並べば x に最も近い s」を選ぶので、同じ数字列になる
ShortestDigits shortest_digits(double magnitude) {
	char text[kTextCapacity];
	const std::to_chars_result written = std::to_chars(text, text + kTextCapacity, magnitude, std::chars_format::scientific);
	if (written.ec != std::errc()) fail_format();

	ShortestDigits out;
	const char* p = text;
	for (; p != written.ptr && *p != 'e'; ++p) {
		if (*p == '.') continue;
		if (out.count == kDigitCapacity) fail_format();
		out.digits[out.count++] = *p;
	}
	if (p == written.ptr) fail_format();
	++p;	//'e'
	bool negative = false;
	if (p != written.ptr && (*p == '+' || *p == '-')) {
		negative = *p == '-';
		++p;
	}
	int exponent = 0;
	const std::from_chars_result read = std::from_chars(p, written.ptr, exponent);
	if (read.ec != std::errc() || read.ptr != written.ptr) fail_format();
	out.point = (negative ? -exponent : exponent) + 1;
	return out;
}

void append_integer(long long value, std::string& out) {
	char text[kTextCapacity];
	const std::to_chars_result written = std::to_chars(text, text + kTextCapacity, value);
	if (written.ec != std::errc()) fail_format();
	out.append(text, written.ptr);
}

void append_digits(const ShortestDigits& d, std::size_t from, std::size_t to, std::string& out) {
	out.append(d.digits + from, d.digits + to);
}

//ECMA-262 Number::toString 手順 6〜10 (x > 0)
void append_positive(double magnitude, std::string& out) {
	const ShortestDigits d = shortest_digits(magnitude);
	const int k = static_cast<int>(d.count);
	const int n = d.point;
	if (k <= n && n <= kMaxPlainPoint) {
		append_digits(d, 0, d.count, out);
		out.append(static_cast<std::size_t>(n - k), '0');
	} else if (0 < n && n <= kMaxPlainPoint) {
		append_digits(d, 0, static_cast<std::size_t>(n), out);
		out.push_back('.');
		append_digits(d, static_cast<std::size_t>(n), d.count, out);
	} else if (kMinPlainPoint < n && n <= 0) {
		out += "0.";
		out.append(static_cast<std::size_t>(-n), '0');
		append_digits(d, 0, d.count, out);
	} else {
		append_digits(d, 0, 1, out);
		if (d.count > 1) {
			out.push_back('.');
			append_digits(d, 1, d.count, out);
		}
		const int exponent = n - 1;
		out.push_back('e');
		out.push_back(exponent < 0 ? '-' : '+');
		append_integer(exponent < 0 ? -static_cast<long long>(exponent) : exponent, out);
	}
}

}

void append_js_number(double value, std::string& out) {
	if (!std::isfinite(value)) {
		out += "null";	//JSON.stringify は NaN・±Infinity を null にする
		return;
	}
	if (value == 0) {
		out.push_back('0');	//-0 も "0"
		return;
	}
	if (std::fabs(value) < kExactIntegerLimit && value == std::trunc(value)) {
		append_integer(static_cast<long long>(value), out);
		return;
	}
	if (value < 0) out.push_back('-');
	append_positive(std::fabs(value), out);
}

}
