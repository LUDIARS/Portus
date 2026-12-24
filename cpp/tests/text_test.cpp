// Domain: foundation-runtime
#include "portus/crypto.hpp"
#include "portus/text.hpp"
#include "portus/util.hpp"
#include "test.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

using namespace portus;

//期待値は Node 24 (V8) の Date.parse・TextDecoder・String#trim・String#length で採った値

namespace {

std::string from_hex(const std::string& text) {
	std::string out;
	if (!hex_decode(text, out)) testing::report_failure(__FILE__, __LINE__, "bad hex in test vector: " + text);
	return out;
}

bool parses_to(const char* text, std::int64_t expected) {
	const auto value = parse_iso8601_ms(text);
	return value && *value == expected;
}

}

TEST(iso8601_accepts, "ISO 8601: Date.parse が ISO 文字列として読む形を同じミリ秒にする") {
	CHECK(parses_to("2026-12-10T12:34:56.789Z", 1796906096789));
	CHECK(parses_to("2022-01-01T00:00:00+00:00", 1640995200000));
	CHECK(parses_to("2020-01-01T00:00:00+09:00", 1577804400000));
	CHECK(parses_to("2020-01-01T00:00:00-23:59", 1577923140000));
	CHECK(parses_to("1970-01-01T00:00:00Z", 0));

	//日付だけの形は UTC
	CHECK(parses_to("2020", 1577836800000));
	CHECK(parses_to("2020-06", 1590969600000));
	CHECK(parses_to("2020-06-15", 1592179200000));
	//日付の短い形にも時刻を続けられる。秒は省略できる
	CHECK(parses_to("2020T10:00Z", 1577872800000));
	CHECK(parses_to("2020-06T10:00Z", 1591005600000));
	CHECK(parses_to("2020-01-01T00:00Z", 1577836800000));

	//小数秒は 1 桁以上。ミリ秒未満は切り捨て
	CHECK(parses_to("2020-01-01T00:00:00.1Z", 1577836800100));
	CHECK(parses_to("2020-01-01T00:00:00.12Z", 1577836800120));
	CHECK(parses_to("2020-01-01T00:00:00.123456789Z", 1577836800123));
	CHECK(parses_to("2020-01-01T00:00:00.9999Z", 1577836800999));

	//V8 は日を 1〜31 で受け、月の長さを超えた分を繰り越す。24:00 は翌日 0 時
	CHECK(parses_to("2026-02-30T00:00:00Z", 1772409600000));
	CHECK(parses_to("2020-01-01T24:00:00Z", 1577923200000));
	CHECK(parses_to("2020-01-01T24:00:00.000Z", 1577923200000));

	//拡張年と、ECMAScript の時刻の範囲 (±8.64e15) の両端
	CHECK(parses_to("+002020-01-01T00:00:00Z", 1577836800000));
	CHECK(parses_to("-000001-01-01T00:00:00Z", -62198755200000));
	CHECK(parses_to("0000-01-01T00:00:00Z", -62167219200000));
	CHECK(parses_to("+275760-09-13T00:00:00.000Z", 8640000000000000));
	CHECK(parses_to("-271821-04-20T00:00:00.000Z", -8640000000000000));

	//iso_time の出力を読み戻せる
	CHECK(parses_to(iso_time(1796906096789).c_str(), 1796906096789));
}

TEST(iso8601_rejects, "ISO 8601: Date.parse が NaN にする値と、地方時・独自書式を拒否する") {
	const char* node_nan[] = {
		"2020-01-01T24:00:01Z", "2020-01-01T24:01Z", "-000000-01-01T00:00:00Z",
		"2020-01-01T00:00:00+24:00", "2020-01-01T00:00:00+09:60",
		"2020-13-01", "2020-00-01", "2020-01-32", "2020-01-00",
		"2020-01-01T25:00Z", "2020-01-01T00:60Z", "2020-01-01T00:00:60Z",
		"+275760-09-13T00:00:00.001Z", "-271821-04-19T23:59:59.999Z", "2020-01-01T00:00:00.Z",
	};
	for (const char* text : node_nan) CHECK(!parse_iso8601_ms(text));

	//Node は受けるが、ここでは受けない形 (オフセット無しの地方時、V8 独自の書式)
	const char* not_iso[] = {
		"2020-01-01T00:00:00", "2020-01-01T00:00", "2020-01-01t00:00:00z", "2020-01-01 00:00:00Z",
		"Wed, 01 Jan 2020 00:00:00 GMT", " 2020-01-01T00:00:00Z", "2020-01-01T00:00:00Z ",
		"2020-01-01Z", "2020-1-01", "20-01-01", "2020-01-01T00:00:00+0900", "2020-01-01T00:00:00+09",
		"", "Z", "T", "+2020-01-01T00:00:00Z",
	};
	for (const char* text : not_iso) CHECK(!parse_iso8601_ms(text));
}

namespace {
constexpr std::int64_t kHourMs = 3600000;
}

TEST(iso8601_local_time, "ISO 8601: オフセットの無い日時だけを呼び出し側の変換で地方時として読み、日付だけの形とオフセット付きは UTC のまま") {
	int calls = 0;
	std::int64_t last_wall = 0;
	//+09:00 (Asia/Tokyo) の地方時を UTC にする
	const LocalTimeToUtc tokyo = [&](std::int64_t wall_ms) -> std::optional<std::int64_t> {
		++calls;
		last_wall = wall_ms;
		return wall_ms - 9 * kHourMs;
	};
	const LocalTimeToUtc new_york_winter = [](std::int64_t wall_ms) -> std::optional<std::int64_t> { return wall_ms + 5 * kHourMs; };
	const LocalTimeToUtc unrepresentable = [](std::int64_t) -> std::optional<std::int64_t> { return std::nullopt; };

	//2028-01-01T10:00 は UTC なら 1830333600000 (Aedilis reservation.md §7 P1 の例)。東京の地方時なら 9 時間前
	CHECK_EQ(parse_iso8601_ms("2028-01-01T10:00", tokyo), std::optional<std::int64_t>(1830301200000));
	CHECK_EQ(last_wall, 1830333600000);
	CHECK_EQ(parse_iso8601_ms("2028-01-01T10:00:00.5", tokyo), std::optional<std::int64_t>(1830301200500));
	CHECK_EQ(parse_iso8601_ms("2028-01-01T10:00:00", new_york_winter), std::optional<std::int64_t>(1830351600000));
	CHECK_EQ(parse_iso8601_ms("2020-01-01T24:00", tokyo), std::optional<std::int64_t>(1577923200000 - 9 * kHourMs));
	CHECK(!parse_iso8601_ms("2028-01-01T10:00", unrepresentable));
	CHECK(!parse_iso8601_ms("2028-01-01T10:00", LocalTimeToUtc()));	//変換を渡さなければ厳密版と同じ
	CHECK(!parse_iso8601_ms("2028-01-01T10:00"));

	//日付だけの形・オフセット付きの形は変換を呼ばない
	calls = 0;
	CHECK_EQ(parse_iso8601_ms("2028-01-01", tokyo), std::optional<std::int64_t>(1830297600000));
	CHECK_EQ(parse_iso8601_ms("2028-01-01T10:00Z", tokyo), std::optional<std::int64_t>(1830333600000));
	CHECK_EQ(parse_iso8601_ms("2028-01-01T10:00+09:00", tokyo), std::optional<std::int64_t>(1830301200000));
	CHECK_EQ(calls, 0);

	//形の崩れたもの・V8 独自の書式は変換に渡さない
	CHECK(!parse_iso8601_ms("2028-01-01T25:00", tokyo));
	CHECK(!parse_iso8601_ms("2028-01-01 10:00", tokyo));
	CHECK(!parse_iso8601_ms("2028/01/01 10:00", tokyo));
	CHECK(!parse_iso8601_ms("2028-01-01T10:00 ", tokyo));
	CHECK_EQ(calls, 0);

	//範囲 (±8.64e15) は変換の後で判定する
	CHECK_EQ(parse_iso8601_ms("+275760-09-13T00:00", tokyo), std::optional<std::int64_t>(8640000000000000 - 9 * kHourMs));
	CHECK(!parse_iso8601_ms("+275760-09-13T00:00", new_york_winter));
	CHECK_EQ(parse_iso8601_ms("-271821-04-19T20:00", new_york_winter), std::optional<std::int64_t>(-8640000000000000 + kHourMs));
	CHECK(!parse_iso8601_ms("-271821-04-19T20:00", tokyo));
	//変換に渡す前の値も ±(8.64e15 + 10 日) で切る (変換関数へ桁のあふれうる値を渡さない)
	calls = 0;
	CHECK(!parse_iso8601_ms("+275760-09-24T00:00", tokyo));
	CHECK(!parse_iso8601_ms("+999999-01-01T00:00", tokyo));
	CHECK_EQ(calls, 0);
}

TEST(js_number_cases, "Number(): JS の Number(string) と同じ値・NaN・Infinity にする") {
	const auto is = [](std::string_view text, double expected) {
		const auto value = js_number(text);
		return value && *value == expected && std::signbit(*value) == std::signbit(expected);
	};
	const double inf = std::numeric_limits<double>::infinity();

	//Aedilis checkin.md 7.6 の CHECKIN_PASSKEY_STREAK_WARN の例
	CHECK(is(" 7 ", 7));
	CHECK(is("1e1", 10));
	CHECK(is("0x10", 16));
	CHECK(is("7.0", 7));
	CHECK(is("", 0));

	//10 進
	CHECK(is("007", 7));
	CHECK(is(".5", 0.5));
	CHECK(is("5.", 5));
	CHECK(is("+.5e1", 5));
	CHECK(is("1.e2", 100));
	CHECK(is("1E-2", 0.01));
	CHECK(is("-12.5", -12.5));
	CHECK(is("35.681236", 35.681236));
	CHECK(is("139.767125", 139.767125));
	CHECK(is("0.1", 0.1));
	CHECK(is("-0", -0.0));
	CHECK(is("+0", 0.0));
	CHECK(is("1796906096789", 1796906096789.0));
	CHECK(is("9007199254740993", 9007199254740992.0));	//2^53 + 1 は最近接偶数へ
	CHECK(is("1e400", inf));
	CHECK(is("-1e400", -inf));
	CHECK(is("1e-400", 0.0));
	CHECK(is("-1e-400", -0.0));
	CHECK(is("0e999999999999999999999", 0.0));
	CHECK(is("4.9406564584124654e-324", 4.9406564584124654e-324));	//最小の非正規化数
	CHECK(is("Infinity", inf));
	CHECK(is("+Infinity", inf));
	CHECK(is("-Infinity", -inf));

	//前後の空白は ECMAScript の空白集合 (trim と同じ)。空白だけなら 0
	CHECK(is("\xC2\xA0\t42\xE3\x80\x80\n", 42));
	CHECK(is(" \n ", 0));
	CHECK(is("\xEF\xBB\xBF" "1", 1));

	//0x / 0o / 0b (大文字も可)。整数で、丸めは最近接偶数。2^1024 以上は Infinity
	CHECK(is("0X1f", 31));
	CHECK(is("0o17", 15));
	CHECK(is("0O0", 0));
	CHECK(is("0b101", 5));
	CHECK(is("0B11111111", 255));
	CHECK(is("0x1fffffffffffff", 9007199254740991.0));
	CHECK(is("0x20000000000001", 9007199254740992.0));
	CHECK(is("0x20000000000003", 9007199254740996.0));
	CHECK(is("0x0000000000000000000000000000000000000000000001", 1));
	CHECK(is("0x1" + std::string(256, '0'), inf));
	CHECK(is("0x" + std::string(256, 'f'), inf));
	CHECK(is("0x" + std::string(255, 'f'), std::ldexp(1.0, 1020)));	//2^1020 - 1 は 53 ビットに丸めて 2^1020
	CHECK(is("0b1" + std::string(1024, '0'), inf));
	CHECK(is("0b1" + std::string(1023, '0'), std::ldexp(1.0, 1023)));
	CHECK(is("0o1" + std::string(341, '0'), std::ldexp(1.0, 1023)));
	CHECK(is("0o2" + std::string(341, '0'), inf));

	//NaN になるもの
	const char* nan_inputs[] = {
		"abc", "1_000", "1e", "1e+", "e1", ".", "+", "-", "+.", ".e1", "1.2.3", "1 2", "--1", "+-1",
		"0x", "0x1.8", "0xg", "-0x10", "+0x10", "0b2", "0o8", "0b", "00x10", "0x 1",
		"inf", "infinity", "INFINITY", "Infinityx", "NaN", "1f", "1d", "１", "\xff", "1\xC2\x85",
	};
	for (const char* text : nan_inputs) CHECK(!js_number(text));
}

TEST(iso_time_to_iso_string, "iso_time: Date.prototype.toISOString と同じ形 (負のエポック・拡張年・範囲外の例外)") {
	CHECK_EQ(iso_time(0), "1970-01-01T00:00:00.000Z");
	CHECK_EQ(iso_time(1796906096789), "2026-12-10T12:34:56.789Z");
	CHECK_EQ(iso_time(-1), "1969-12-31T23:59:59.999Z");
	CHECK_EQ(iso_time(-1000), "1969-12-31T23:59:59.000Z");
	CHECK_EQ(iso_time(-86400001), "1969-12-30T23:59:59.999Z");
	CHECK_EQ(iso_time(951782400000), "2000-02-29T00:00:00.000Z");
	CHECK_EQ(iso_time(-62167219200000), "0000-01-01T00:00:00.000Z");
	CHECK_EQ(iso_time(-62167219200001), "-000001-12-31T23:59:59.999Z");
	CHECK_EQ(iso_time(-62198755200000), "-000001-01-01T00:00:00.000Z");
	CHECK_EQ(iso_time(253402300799999), "9999-12-31T23:59:59.999Z");
	CHECK_EQ(iso_time(253402300800000), "+010000-01-01T00:00:00.000Z");
	CHECK_EQ(iso_time(8640000000000000), "+275760-09-13T00:00:00.000Z");
	CHECK_EQ(iso_time(-8640000000000000), "-271821-04-20T00:00:00.000Z");
	CHECK_THROWS(iso_time(8640000000000001));
	CHECK_THROWS(iso_time(-8640000000000001));

	//parse_iso8601_ms で読み戻せる
	const std::int64_t samples[] = {
		0, -1, 1796906096789, -62167219200001, 253402300800000, 8640000000000000, -8640000000000000, 1830333600000,
	};
	for (const std::int64_t ms : samples) CHECK_EQ(parse_iso8601_ms(iso_time(ms)), std::optional<std::int64_t>(ms));
}

TEST(utf8_decode_whatwg, "UTF-8 decode: TextDecoder と同じく不正な最大部分列ごとに U+FFFD にする") {
	struct Case {
		const char* input;
		const char* expected;
	};
	const Case cases[] = {
		{ "41efbbbf", "41efbbbf" },					//先頭以外の BOM は残る
		{ "c0af", "efbfbdefbfbd" },					//冗長表現
		{ "eda080", "efbfbdefbfbdefbfbd" },			//サロゲート
		{ "edbfbf", "efbfbdefbfbdefbfbd" },
		{ "f4908080", "efbfbdefbfbdefbfbdefbfbd" },	//U+10FFFF 超
		{ "e381", "efbfbd" },						//途中で切れた列は 1 つにまとめる
		{ "e38141", "efbfbd41" },					//切れた直後のバイトは読み直す
		{ "f09f9880", "f09f9880" },
		{ "f09f98", "efbfbd" },
		{ "ff", "efbfbd" },
		{ "80", "efbfbd" },
		{ "e0a080", "e0a080" },
		{ "e09f80", "efbfbdefbfbdefbfbd" },
		{ "f0808080", "efbfbdefbfbdefbfbdefbfbd" },
		{ "ee8080", "ee8080" },
		{ "c3", "efbfbd" },
		{ "c328", "efbfbd28" },
		{ "f8888080", "efbfbdefbfbdefbfbdefbfbd" },
	};
	for (const Case& c : cases) CHECK_EQ(hex(utf8_decode_lossy(from_hex(c.input))), std::string(c.expected));

	//先頭の BOM は 1 つだけ除く。strip_bom = false なら残す (Buffer#toString と同じ)
	CHECK_EQ(utf8_decode_lossy(from_hex("efbbbf41")), "A");
	CHECK_EQ(hex(utf8_decode_lossy(from_hex("efbbbfefbbbf"))), "efbbbf");
	CHECK_EQ(hex(utf8_decode_lossy(from_hex("efbbbf41"), false)), "efbbbf41");
	CHECK_EQ(utf8_decode_lossy("こんにちは😀"), "こんにちは😀");
	CHECK_EQ(utf8_decode_lossy(""), "");
	CHECK(utf8_valid(utf8_decode_lossy(from_hex("41c0afeda080f4908080e381ff"))));
}

TEST(utf16_length_cases, "UTF-16 長: JS の String#length と同じ数を返す") {
	CHECK_EQ(utf16_length(""), 0u);
	CHECK_EQ(utf16_length("abc"), 3u);
	CHECK_EQ(utf16_length("😀あa"), 4u);
	CHECK_EQ(utf16_length("制作A"), 3u);
	CHECK_EQ(utf16_length(from_hex("efbbbf41")), 2u);	//BOM も 1 単位
	CHECK_EQ(utf16_length(from_hex("c0af")), 2u);
	CHECK_EQ(utf16_length(from_hex("eda080")), 3u);
	CHECK_EQ(utf16_length(from_hex("f4908080")), 4u);
	CHECK_EQ(utf16_length(from_hex("e381")), 1u);
	CHECK_EQ(utf16_length(from_hex("efbbbfefbbbf")), 2u);
}

TEST(ecma_trim_cases, "trim: ECMAScript の WhiteSpace と LineTerminator だけを両端から除く") {
	const std::string spaces =
		"\t\n\v\f\r \xC2\xA0\xE1\x9A\x80"
		"\xE2\x80\x80\xE2\x80\x81\xE2\x80\x82\xE2\x80\x83\xE2\x80\x84\xE2\x80\x85\xE2\x80\x86"
		"\xE2\x80\x87\xE2\x80\x88\xE2\x80\x89\xE2\x80\x8A\xE2\x80\xA8\xE2\x80\xA9\xE2\x80\xAF"
		"\xE2\x81\x9F\xE3\x80\x80\xEF\xBB\xBF";
	CHECK_EQ(ecma_trim(spaces + "x" + spaces), "x");
	CHECK_EQ(ecma_trim(spaces + "a b" + spaces), "a b");
	CHECK_EQ(ecma_trim(spaces), "");
	CHECK_EQ(ecma_trim(""), "");
	CHECK_EQ(ecma_trim("x\xE3\x80\x80"), "x");

	//U+180E・U+200B・U+0085 は空白ではない
	CHECK_EQ(ecma_trim("\xE1\xA0\x8E x \xE1\xA0\x8E"), "\xE1\xA0\x8E x \xE1\xA0\x8E");
	CHECK_EQ(ecma_trim("\xE2\x80\x8B x"), "\xE2\x80\x8B x");
	CHECK_EQ(ecma_trim("\xC2\x85x"), "\xC2\x85x");

	//不正なバイトは空白ではない。不正な列の後ろの空白は除く (復号してから trim したのと同じ)
	CHECK_EQ(ecma_trim("\xff "), "\xff");
	CHECK_EQ(ecma_trim(" \xff"), "\xff");
	CHECK_EQ(ecma_trim("\xE2\x80\x80\x80"), "\x80");
	CHECK_EQ(ecma_trim("x\xE2\x80"), "x\xE2\x80");

	CHECK(is_ecma_whitespace(0x0009));
	CHECK(is_ecma_whitespace(0x200A));
	CHECK(is_ecma_whitespace(0xFEFF));
	CHECK(!is_ecma_whitespace(0x0085));
	CHECK(!is_ecma_whitespace(0x180E));
	CHECK(!is_ecma_whitespace(0x200B));
	CHECK(!is_ecma_whitespace(0x0041));
}
