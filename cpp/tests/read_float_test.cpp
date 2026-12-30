// Domain: foundation-runtime
//double の字句の読み取り。std::from_chars を使う環境でも、strtod_l で代える環境 (macOS) でも、同じ値と同じ失敗になる
#include "../src/core/read_float.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

#include "test.hpp"

namespace {

using portus::detail::read_float;

constexpr double kUntouched = 12345;

std::uint64_t bits(std::string_view text, std::chars_format format = std::chars_format::general) {
	double value = kUntouched;
	const auto read = read_float(text, value, format);
	CHECK(read.ec == std::errc());
	CHECK(read.ptr == text.data() + text.size());
	return std::bit_cast<std::uint64_t>(value);
}

void check_out_of_range(std::string_view text, std::chars_format format = std::chars_format::general) {
	double value = kUntouched;
	const auto read = read_float(text, value, format);
	CHECK(read.ec == std::errc::result_out_of_range);
	CHECK(read.ptr == text.data() + text.size());
	CHECK(value == kUntouched);
}

}

TEST(read_float_rounding, "10 進の字句を、最も近い double に最近接偶数で丸める") {
	CHECK_EQ(bits("0.1"), std::uint64_t{ 0x3fb999999999999a });
	CHECK_EQ(bits("-1.5e3"), std::uint64_t{ 0xc097700000000000 });
	CHECK_EQ(bits("9007199254740993"), std::uint64_t{ 0x4340000000000000 });	//2^53 + 1 は並ぶので偶数へ
	CHECK_EQ(bits("9007199254740993.0000000000000000000001"), std::uint64_t{ 0x4340000000000001 });
	CHECK_EQ(bits("1.7976931348623157e308"), std::uint64_t{ 0x7fefffffffffffff });
	CHECK_EQ(bits("2.2250738585072011e-308"), std::uint64_t{ 0x000fffffffffffff });	//非正規化数の最大
	CHECK_EQ(bits("5e-324"), std::uint64_t{ 1 });
}

TEST(read_float_zero, "0 は指数に関わらず 0 で、符号を残す") {
	CHECK_EQ(bits("0"), std::uint64_t{ 0 });
	CHECK_EQ(bits("-0.000"), std::uint64_t{ 0x8000000000000000 });
	CHECK_EQ(bits("0e999999999999"), std::uint64_t{ 0 });
}

TEST(read_float_out_of_range, "範囲外は、読み終えた位置を返して値を書かない") {
	check_out_of_range("1.8e308");
	check_out_of_range("-1e400");
	check_out_of_range("1e-400");
	check_out_of_range("-0.001e-330");
	check_out_of_range(std::string(256, 'f'), std::chars_format::hex);	//2^1024 へ丸め上がる
}

TEST(read_float_hex, "16 進の整数を、前置きなしで読む") {
	CHECK_EQ(bits("ff", std::chars_format::hex), std::uint64_t{ 0x406fe00000000000 });
	CHECK_EQ(bits("20000000000001", std::chars_format::hex), std::uint64_t{ 0x4340000000000000 });	//2^53 + 1
	CHECK_EQ(bits("20000000000003", std::chars_format::hex), std::uint64_t{ 0x4340000000000002 });	//2^53 + 3
}

TEST(read_float_stops, "字句の途中までしか読めなければ、その位置を返す") {
	double value = kUntouched;
	const std::string_view text = "1.5x";
	const auto read = read_float(text, value, std::chars_format::general);
	CHECK(read.ec == std::errc());
	CHECK_EQ(read.ptr - text.data(), std::ptrdiff_t{ 3 });
	CHECK(value == 1.5);

	value = kUntouched;
	const std::string_view none = "x";
	const auto failed = read_float(none, value, std::chars_format::general);
	CHECK(failed.ec == std::errc::invalid_argument);
	CHECK(failed.ptr == none.data());
	CHECK(value == kUntouched);
}
