// Domain: foundation-runtime
//JSON の出力を JSON.stringify にそろえた点と、解析の上限 (spec/feature/json-stringify.md)
#include <lorica/input_budget.hpp>

#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "portus/json.hpp"
#include "test.hpp"

using namespace portus;

namespace {

enum class Thrown { nothing, limit, syntax, other };

//f が投げた例外の種類。message があれば文言も、limit があれば JsonLimitError の理由も返す
template <class F>
Thrown thrown_by(F&& f, std::string* message = nullptr, JsonLimit* limit = nullptr) {
	try {
		f();
	} catch (const JsonLimitError& e) {
		if (message) *message = e.what();
		if (limit) *limit = e.limit();
		return Thrown::limit;
	} catch (const JsonError& e) {
		if (message) *message = e.what();
		return Thrown::syntax;
	} catch (...) {
		return Thrown::other;
	}
	return Thrown::nothing;
}

JsonParseLimits limits_of(std::size_t max_bytes, std::size_t max_values, std::size_t max_depth) {
	JsonParseLimits limits;
	limits.max_bytes = max_bytes;
	limits.max_values = max_values;
	limits.max_depth = max_depth;
	return limits;
}

lorica::budget_limits budget_of(std::size_t bytes, std::size_t elements, std::size_t allocations, std::size_t depth) {
	lorica::budget_limits limits{};
	limits.bytes = bytes;
	limits.elements = elements;
	limits.allocations = allocations;
	limits.depth = depth;
	return limits;
}

constexpr std::size_t kUnlimited = (std::numeric_limits<std::size_t>::max)();

//予算に計上する大きさ (spec/feature/json-stringify.md の「予算への計上」)
constexpr std::size_t kTextSlack = 16;	//文字列の中身 1 個の確保の丸め
constexpr std::size_t kIndexNode = 4 * sizeof(void*) + 2 * sizeof(std::size_t);	//キーの索引の節 1 個
constexpr std::size_t kValueSlot = sizeof(Json);	//配列の要素の置き場 1 個
constexpr std::size_t kMemberSlot = sizeof(Json::Member);	//オブジェクトのメンバーの置き場 1 個

JsonParseLimits keeping_surrogates() {
	JsonParseLimits limits;
	limits.lone_surrogates = JsonLoneSurrogate::keep;
	return limits;
}

//Json::parse(text, 第 2 引数) がコンパイルできるか (波括弧で渡す形を削除した多重定義で止めていることの確認)
template <class Text, class = void>
struct parses_with_empty_braces : std::false_type {};
template <class Text>
struct parses_with_empty_braces<Text, std::void_t<decltype(Json::parse(std::declval<Text>(), {}))>> : std::true_type {};

template <class Text, class = void>
struct parses_with_one_braced_size : std::false_type {};
template <class Text>
struct parses_with_one_braced_size<Text, std::void_t<decltype(Json::parse(std::declval<Text>(), { 131072 }))>> : std::true_type {};

template <class Text, class = void>
struct parses_with_three_braced_sizes : std::false_type {};
template <class Text>
struct parses_with_three_braced_sizes<Text, std::void_t<decltype(Json::parse(std::declval<Text>(), { 131072, 1000, 16 }))>> : std::true_type {};

template <class Text, class = void>
struct parses_with_depth : std::false_type {};
template <class Text>
struct parses_with_depth<Text, std::void_t<decltype(Json::parse(std::declval<Text>(), 32))>> : std::true_type {};

template <class Text, class = void>
struct parses_with_limits : std::false_type {};
template <class Text>
struct parses_with_limits<Text, std::void_t<decltype(Json::parse(std::declval<Text>(), std::declval<const JsonParseLimits&>()))>> : std::true_type {};

template <class Text, class = void>
struct parses_with_typed_braces : std::false_type {};
template <class Text>
struct parses_with_typed_braces<Text, std::void_t<decltype(Json::parse(std::declval<Text>(), JsonParseLimits{ 131072 }))>> : std::true_type {};

static_assert(!parses_with_empty_braces<std::string_view>::value, "parse(text, {}) は深さ 0 の多重定義に渡るので止める");
static_assert(!parses_with_one_braced_size<std::string_view>::value, "parse(text, {n}) は深さ n の多重定義に渡るので止める");
static_assert(!parses_with_three_braced_sizes<std::string_view>::value, "並びで渡す形も止め、JsonParseLimits の型名か変数で渡させる");
static_assert(parses_with_depth<std::string_view>::value, "従来の parse(text, max_depth) は使える");
static_assert(parses_with_limits<std::string_view>::value, "JsonParseLimits の変数は渡せる");
static_assert(parses_with_typed_braces<std::string_view>::value, "型名付きの JsonParseLimits{...} は渡せる");

}

TEST(json_number_ecmascript, "JSON: 数値は JSON.stringify と同じ表記 (ECMAScript Number::toString)") {
	//右は Node (V8) の JSON.stringify(x) の結果
	const std::vector<std::pair<double, std::string>> cases = {
		{ 0.0, "0" },
		{ -0.0, "0" },
		{ 1, "1" },
		{ -1, "-1" },
		{ 1.5, "1.5" },
		{ -2.5, "-2.5" },
		{ 0.5, "0.5" },
		{ 0.1, "0.1" },
		{ 0.1 + 0.2, "0.30000000000000004" },
		{ 1.0 / 3, "0.3333333333333333" },
		{ 100.0 / 3, "33.333333333333336" },
		{ 4.35, "4.35" },
		{ 35.6812, "35.6812" },
		{ 139.7671, "139.7671" },
		{ 123.456, "123.456" },
		{ 1765350000000.0, "1765350000000" },
		{ 9007199254740991.0, "9007199254740991" },
		{ 9007199254740992.0, "9007199254740992" },
		{ 1e16, "10000000000000000" },
		{ 9223372036854775808.0, "9223372036854776000" },
		{ 18446744073709551616.0, "18446744073709552000" },
		{ 1e20, "100000000000000000000" },
		{ 123456789012345680000.0, "123456789012345680000" },
		{ 1e21, "1e+21" },
		{ 1.5e21, "1.5e+21" },
		{ 1e300, "1e+300" },
		{ -1.5e300, "-1.5e+300" },
		{ 1e-6, "0.000001" },
		{ 1.2e-6, "0.0000012" },
		{ 0.000123, "0.000123" },
		{ 1e-7, "1e-7" },
		{ 1.5e-7, "1.5e-7" },
		{ -1e-7, "-1e-7" },
		{ 5e-324, "5e-324" },
		{ 2.2250738585072014e-308, "2.2250738585072014e-308" },
		{ 1.7976931348623157e308, "1.7976931348623157e+308" },
		{ static_cast<double>(0.1f), "0.10000000149011612" },
	};
	for (const auto& c : cases) {
		if (Json(c.first).dump() != c.second) testing::report_failure(__FILE__, __LINE__, "dump " + c.second + " -> " + Json(c.first).dump());
	}
	CHECK_EQ(Json(std::numeric_limits<double>::quiet_NaN()).dump(), "null");
	CHECK_EQ(Json(std::numeric_limits<double>::infinity()).dump(), "null");
	CHECK_EQ(Json(-std::numeric_limits<double>::infinity()).dump(), "null");
	CHECK_EQ(Json::array({ 1.5, std::numeric_limits<double>::quiet_NaN(), -0.0 }).dump(), "[1.5,null,0]");
	//AI・Push などの外向きの本文も同じ表記になる (以前は 0.69999999999999996)
	CHECK_EQ(Json::object({ { "temperature", 0.7 }, { "exp", 1765350000 } }).dump(), "{\"temperature\":0.7,\"exp\":1765350000}");
}

TEST(json_number_roundtrip, "JSON: 数値の表記は解析すると同じ値に戻り、指数形は JS の境目と形に従う") {
	std::uint64_t state = 0x9E3779B97F4A7C15ull;
	int checked = 0;
	for (int i = 0; i < 20000; ++i) {
		state = state * 6364136223846793005ull + 1442695040888963407ull;	//決定的な疑似乱数 (再現できるように固定)
		double value = 0;
		std::memcpy(&value, &state, sizeof(value));
		if (value != value || value - value != 0) continue;	//NaN・無限は別のテスト
		++checked;
		const std::string text = Json(value).dump();
		if (Json::parse(text).as_number() != value) testing::report_failure(__FILE__, __LINE__, "roundtrip " + text);
		if (text.size() > 25) testing::report_failure(__FILE__, __LINE__, "too long " + text);	//最長は "-0.0000012345678901234567"
		const double magnitude = value < 0 ? -value : value;
		const std::size_t e = text.find('e');
		const bool plain = magnitude == 0 || (magnitude >= 1e-6 && magnitude < 1e21);
		if (plain != (e == std::string::npos)) testing::report_failure(__FILE__, __LINE__, "exponent form " + text);
		if (e != std::string::npos) {
			//JS は 1e-7・1e+21 の形。符号を必ず付け、指数に先頭の 0 を付けない
			if (e + 2 >= text.size() || (text[e + 1] != '+' && text[e + 1] != '-') || text[e + 2] == '0')
				testing::report_failure(__FILE__, __LINE__, "exponent digits " + text);
		}
		if (text.find(".0e") != std::string::npos || (e == std::string::npos && text.find('.') != std::string::npos && text.back() == '0'))
			testing::report_failure(__FILE__, __LINE__, "trailing zero " + text);
	}
	CHECK(checked > 19000);
}

TEST(json_string_escape, "JSON: 文字列のエスケープは JSON.stringify と同じ") {
	CHECK_EQ(json_quote(std::string("\b\f\n\r\t\"\\/", 8)), "\"\\b\\f\\n\\r\\t\\\"\\\\/\"");
	CHECK_EQ(json_quote(std::string("\x00\x01\x1b\x1f", 4)), "\"\\u0000\\u0001\\u001b\\u001f\"");	//他の制御文字は小文字の 16 進
	CHECK_EQ(json_quote("a\x7f" "b"), "\"a\x7f" "b\"");	//DEL はそのまま
	CHECK_EQ(json_quote("あ\xE2\x80\xA8😀"), "\"あ\xE2\x80\xA8😀\"");	//非 ASCII (U+2028 を含む) はそのまま
	CHECK_EQ(Json::object({ { "k\x08", "v\x0c" } }).dump(), "{\"k\\b\":\"v\\f\"}");
	//解析して出し直しても同じ形
	CHECK_EQ(Json::parse("\"\\u0008\\u000C\\u007F\\u0001\"").dump(), "\"\\b\\f\x7f\\u0001\"");
}

TEST(json_key_order, "JSON: 出力のキーは JS と同じく配列添字の形を昇順に先、残りを書いた順") {
	const Json mixed = Json::object({
		{ "b", 1 }, { "2", 2 }, { "a", 3 }, { "1", 4 }, { "01", 5 }, { "-1", 6 },
		{ "4294967294", 7 }, { "4294967295", 8 }, { "1.5", 9 }, { "", 10 }, { " 3", 11 },
	});
	CHECK_EQ(mixed.dump(), "{\"1\":4,\"2\":2,\"4294967294\":7,\"b\":1,\"a\":3,\"01\":5,\"-1\":6,\"4294967295\":8,\"1.5\":9,\"\":10,\" 3\":11}");
	//読み出しの順は書いた順のまま
	CHECK_EQ(mixed.members()[0].first, "b");
	//数値の昇順 (文字列の順ではない)
	CHECK_EQ(Json::parse("{\"z\":1,\"10\":2,\"9\":3,\"0\":4}").dump(), "{\"0\":4,\"9\":3,\"10\":2,\"z\":1}");
	//同じキーは最初の位置に最後の値 (JSON.parse → JSON.stringify と同じ)
	CHECK_EQ(Json::parse("{\"a\":1,\"b\":2,\"a\":3}").dump(), "{\"a\":3,\"b\":2}");
	CHECK_EQ(Json::parse("[{\"1\":1,\"0\":0}]").dump(), "[{\"0\":0,\"1\":1}]");
	CHECK_EQ(Json::object({ { "y", 1 }, { "x", 2 } }).dump(), "{\"y\":1,\"x\":2}");
}

TEST(json_parse_limits, "JSON: 解析の上限 (バイト数・値の数・深さ) と失敗の種類・理由") {
	std::string message;
	JsonLimit limit = JsonLimit::budget;
	//バイト数: 解析の前に長さだけで断る
	CHECK(Json::parse("[1,2]", limits_of(5, kUnlimited, 64)).is_array());
	CHECK(thrown_by([] { Json::parse("[1,2]", limits_of(4, kUnlimited, 64)); }, &message, &limit) == Thrown::limit);
	CHECK_EQ(message, "invalid json: too large at 4");
	CHECK(limit == JsonLimit::bytes);
	//長さは構文より先に見る (本文の大きさで 413 を返す呼び出し側が、壊れた大きな本文も 413 にできる)
	CHECK(thrown_by([] { Json::parse("[1,", limits_of(2, kUnlimited, 64)); }, nullptr, &limit) == Thrown::limit);
	CHECK(limit == JsonLimit::bytes);

	//値の数: キーは数えず、配列・オブジェクト自身も 1 個
	CHECK(Json::parse("[1,2,3]", limits_of(kUnlimited, 4, 64)).is_array());
	CHECK(thrown_by([] { Json::parse("[1,2,3]", limits_of(kUnlimited, 3, 64)); }, &message, &limit) == Thrown::limit);
	CHECK_EQ(message, "invalid json: too many values at 5");
	CHECK(limit == JsonLimit::values);
	CHECK(Json::parse("{\"a\":1,\"b\":[]}", limits_of(kUnlimited, 3, 64)).is_object());
	CHECK(thrown_by([] { Json::parse("{\"a\":1,\"b\":[]}", limits_of(kUnlimited, 2, 64)); }) == Thrown::limit);

	//深さ: 根を 0 とする絶対値。従来の Json::parse(text, max_depth) と同じ数え方
	CHECK(Json::parse("[]", limits_of(kUnlimited, kUnlimited, 0)).is_array());
	CHECK(thrown_by([] { Json::parse("[1]", limits_of(kUnlimited, kUnlimited, 0)); }, nullptr, &limit) == Thrown::limit);
	CHECK(limit == JsonLimit::depth);
	CHECK(Json::parse(std::string(65, '[') + std::string(65, ']')).is_array());
	CHECK(thrown_by([] { Json::parse(std::string(66, '[') + std::string(66, ']')); }, &message, &limit) == Thrown::limit);
	CHECK_EQ(message, "invalid json: too deep at 65");
	CHECK(limit == JsonLimit::depth);
	CHECK(thrown_by([] { Json::parse("[[1]]", 1); }) == Thrown::limit);

	//上限の失敗も JsonError として受けられる (既存の catch を壊さない)。構文の誤りは JsonLimitError ではない
	bool caught = false;
	try {
		Json::parse("[[1]]", 1);
	} catch (const JsonError&) {
		caught = true;
	}
	CHECK(caught);
	CHECK(thrown_by([] { Json::parse("[1,]", limits_of(kUnlimited, kUnlimited, 64)); }) == Thrown::syntax);
	//値の先頭に置けない文字は、値を数える前に構文の誤りにする
	CHECK(thrown_by([] { Json::parse("[1,]", limits_of(kUnlimited, 2, 64)); }, &message) == Thrown::syntax);
	CHECK_EQ(message, "invalid json: unexpected character at 3");
	CHECK(thrown_by([] { Json::parse("[1,x]", limits_of(kUnlimited, 2, 64)); }) == Thrown::syntax);
	//上限は読み進めながら見るので、上限に掛かる位置より後ろの誤りは上限の失敗になる (どちらも 400 に写す想定)
	CHECK(thrown_by([] { Json::parse("[1,2,3", limits_of(kUnlimited, 3, 64)); }) == Thrown::limit);
	CHECK(thrown_by([] { Json::parse("[1,2", limits_of(kUnlimited, 3, 64)); }) == Thrown::syntax);
}

TEST(json_parse_overloads, "JSON: 波括弧で渡す第 2 引数は深さの多重定義に渡らない") {
	//コンパイル時の確認はファイル先頭の static_assert。ここでは型名付き・変数で渡す形が上限として効くことを見る
	CHECK(thrown_by([] { Json::parse("[1,2]", JsonParseLimits{ 4 }); }, nullptr) == Thrown::limit);
	const JsonParseLimits defaults{};
	CHECK(Json::parse(std::string(64, '[') + std::string(64, ']'), defaults).is_array());	//既定は深さ 64 (深さ 0 にならない)
	CHECK(Json::parse("{\"a\":[1]}", JsonParseLimits{}).is_object());
	CHECK(Json::parse("[[1]]", 2).is_array());	//従来の深さの多重定義
}

TEST(json_parse_budget, "JSON: lorica::input_budget へ確保の前に計上し、深さも予算で見る") {
	//文字列: 要素 1、中身は引用符の間の元の長さ + 丸め、確保 1。ちょうどで通り、1 足りなければ断る
	{
		lorica::input_budget budget(budget_of(3 + kTextSlack, 1, 1, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK_EQ(Json::parse("\"abc\"", limits).as_string(), "abc");
		CHECK_EQ(budget.remaining().bytes, 0u);
		CHECK_EQ(budget.remaining().elements, 0u);
		CHECK_EQ(budget.remaining().allocations, 0u);
	}
	{
		lorica::input_budget budget(budget_of(3 + kTextSlack - 1, 1, 1, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		std::string message;
		JsonLimit limit = JsonLimit::bytes;
		CHECK(thrown_by([&] { Json::parse("\"abc\"", limits); }, &message, &limit) == Thrown::limit);
		CHECK_EQ(message, "invalid json: budget exhausted at 0");
		CHECK(limit == JsonLimit::budget);
	}
	//エスケープは元の表記の長さで数える (復号後の長さの上限)
	{
		lorica::input_budget budget(budget_of(6 + kTextSlack, 1, 1, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK_EQ(Json::parse("\"\\u3042\"", limits).as_string(), "あ");
		CHECK_EQ(budget.remaining().bytes, 0u);
	}

	//オブジェクト: 値 2 個 (オブジェクトと文字列)、索引の番兵の節、キーと値の中身、メンバーの置き場 1 個、索引の節 1 個
	{
		lorica::input_budget budget(budget_of(10000, 100, 100, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK(Json::parse("{\"ab\":\"c\"}", limits).is_object());
		CHECK_EQ(10000 - budget.remaining().bytes, kIndexNode + (2 + kTextSlack) + (1 + kTextSlack) + kMemberSlot + kIndexNode);
		CHECK_EQ(100 - budget.remaining().elements, 2u);
		CHECK_EQ(100 - budget.remaining().allocations, 5u);	//番兵、キーの中身、値の中身、置き場、節
	}
	//空のオブジェクトも索引の番兵の分だけ計上する
	{
		lorica::input_budget budget(budget_of(kIndexNode, 1, 1, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK(Json::parse("{}", limits).is_object());
		CHECK_EQ(budget.remaining().bytes, 0u);
		CHECK_EQ(budget.remaining().allocations, 0u);
	}
	//重複したキー: 2 つ目のキーの中身は計上するが、置き場と節は増えない
	{
		lorica::input_budget budget(budget_of(10000, 100, 100, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK_EQ(Json::parse("{\"a\":1,\"a\":2}", limits).dump(), "{\"a\":2}");
		CHECK_EQ(10000 - budget.remaining().bytes, kIndexNode + 2 * (1 + kTextSlack) + kMemberSlot + kIndexNode);
		CHECK_EQ(100 - budget.remaining().elements, 3u);
		CHECK_EQ(100 - budget.remaining().allocations, 5u);
	}
	//配列の置き場は倍に広げ、広げるたびに新しい置き場の全体と確保 1 回を計上する (1 → 2 → 4)。数値・真偽値・null は確保しない
	{
		lorica::input_budget budget(budget_of(7 * kValueSlot, 4, 3, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK(Json::parse("[1,true,null]", limits).is_array());
		CHECK_EQ(budget.remaining().bytes, 0u);
		CHECK_EQ(budget.remaining().elements, 0u);
		CHECK_EQ(budget.remaining().allocations, 0u);
	}
	{
		lorica::input_budget budget(budget_of(7 * kValueSlot, 4, 2, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK(thrown_by([&] { Json::parse("[1,true,null]", limits); }) == Thrown::limit);
	}
	//5 個なら 1 + 2 + 4 + 8 個分 (伸ばし方が標準ライブラリに依らない)
	{
		lorica::input_budget budget(budget_of(10000, 100, 100, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK(Json::parse("[0,0,0,0,0]", limits).items().size() == 5);
		CHECK_EQ(10000 - budget.remaining().bytes, 15 * kValueSlot);
		CHECK_EQ(100 - budget.remaining().elements, 6u);
		CHECK_EQ(100 - budget.remaining().allocations, 4u);
	}

	//要素数の予算
	{
		lorica::input_budget budget(budget_of(kUnlimited, 3, kUnlimited, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		JsonLimit limit = JsonLimit::bytes;
		CHECK(thrown_by([&] { Json::parse("[1,2,3]", limits); }, nullptr, &limit) == Thrown::limit);
		CHECK(limit == JsonLimit::budget);
	}
	//予算の深さ (根を 0 とする絶対値) は JsonParseLimits::max_depth と両方見る
	{
		lorica::input_budget budget(budget_of(kUnlimited, kUnlimited, kUnlimited, 1));
		JsonParseLimits limits;
		limits.budget = &budget;
		JsonLimit limit = JsonLimit::bytes;
		CHECK(Json::parse("[[]]", limits).is_array());
		CHECK(thrown_by([&] { Json::parse("[[1]]", limits); }, nullptr, &limit) == Thrown::limit);
		CHECK(limit == JsonLimit::depth);
	}
	//大きな文字列は確保する前に断る
	{
		lorica::input_budget budget(budget_of(1024, kUnlimited, kUnlimited, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		const std::string big = "[\"" + std::string(1024 * 1024, 'x') + "\"]";
		CHECK(thrown_by([&] { Json::parse(big, limits); }) == Thrown::limit);
	}
	//閉じていない文字列は末尾までを上限として数え、予算が足りれば構文の誤りになる
	{
		lorica::input_budget budget(budget_of(10000, 100, 100, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		CHECK(thrown_by([&] { Json::parse("\"abc", limits); }) == Thrown::syntax);
	}
	//生の制御文字で長さの見積もりを止めるので、後ろが長くても予算切れではなく構文の誤りになる (JSON.parse と同じく 400 の側)
	{
		lorica::input_budget budget(budget_of(2 + kTextSlack, 100, 100, 8));
		JsonParseLimits limits;
		limits.budget = &budget;
		const std::string text = std::string("\"ab\x01") + std::string(1024 * 1024, 'x') + "\"";
		std::string message;
		CHECK(thrown_by([&] { Json::parse(text, limits); }, &message) == Thrown::syntax);
		CHECK_EQ(message, "invalid json: control character in string at 4");
	}
}

TEST(json_lone_surrogate, "JSON: 対にならないサロゲートを残すと、JSON.stringify と同じく u 形式で出し直す") {
	const JsonParseLimits keep = keeping_surrogates();
	//右は Node の JSON.stringify(JSON.parse(左)) の結果
	const std::vector<std::pair<std::string, std::string>> cases = {
		{ "\"\\ud800x\"", "\"\\ud800x\"" },
		{ "\"\\udc00\"", "\"\\udc00\"" },
		{ "\"\\uD800\"", "\"\\ud800\"" },	//16 進は小文字で出す
		{ "\"x\\udbff\"", "\"x\\udbff\"" },
		{ "\"\\ud800\\u0041\"", "\"\\ud800A\"" },
		{ "\"\\ud800\\ud83d\\ude00\"", "\"\\ud800😀\"" },
		{ "\"\\ude00\\ud83d\"", "\"\\ude00\\ud83d\"" },	//低位の後ろの高位は対にならない
		{ "\"\\ud83d\\ude00\"", "\"😀\"" },
		{ "\"\\udbff\\udfff\"", "\"\xF4\x8F\xBF\xBF\"" },	//U+10FFFF
		{ "{\"\\ud800\":1,\"a\\udfff\":2}", "{\"\\ud800\":1,\"a\\udfff\":2}" },	//counts_json のキー (checkin.md 7.12)
		{ "[\"\\ud800\",\"\\udc00\"]", "[\"\\ud800\",\"\\udc00\"]" },
	};
	for (const auto& c : cases) {
		const std::string out = Json::parse(c.first, keep).dump();
		if (out != c.second) testing::report_failure(__FILE__, __LINE__, "keep " + c.first + " -> " + out);
	}
	//持ち方は WTF-8 の 3 バイト
	CHECK_EQ(Json::parse("\"\\ud800x\"", keep).as_string(), "\xED\xA0\x80" "x");
	CHECK_EQ(Json::parse("\"\\udfff\"", keep).as_string(), "\xED\xBF\xBF");

	//既定は従来どおり U+FFFD に置き換え、出力もそのまま
	CHECK_EQ(Json::parse("\"\\ud800x\"").as_string(), "\xEF\xBF\xBD" "x");
	CHECK_EQ(Json::parse("\"\\ud800x\"").dump(), "\"\xEF\xBF\xBD" "x\"");

	//出力は解析を経ない文字列にも効く。JS と同じく高位と低位が並べば 1 文字 (U+D800 と U+DC00 をつないだ文字列の JSON.stringify は "𐀀")
	CHECK_EQ(Json(std::string("\xED\xA0\x80" "\xED\xB0\x80")).dump(), "\"\xF0\x90\x80\x80\"");
	CHECK_EQ(json_quote("\xED\xB0\x80" "\xED\xA0\x80"), "\"\\udc00\\ud800\"");
	//サロゲートでない並びと不正な UTF-8 はそのまま (U+D7FF、途中で切れた並び、続きが継続バイトでない並び)
	CHECK_EQ(json_quote("\xED\x9F\xBF"), "\"\xED\x9F\xBF\"");
	CHECK_EQ(json_quote("\xED\xA0"), "\"\xED\xA0\"");
	CHECK_EQ(json_quote("\xED\xA0" "A"), "\"\xED\xA0" "A\"");

	//解析し直すと同じ符号単位に戻る
	const std::string once = Json::parse("[\"\\ud800\",\"\\udfff!\"]", keep).dump();
	CHECK_EQ(Json::parse(once, keep).dump(), once);

	//予算: 残しても復号後の長さは元の表記より短い (6 文字 → 3 バイト)
	{
		lorica::input_budget budget(budget_of(6 + kTextSlack, 1, 1, 8));
		JsonParseLimits limits = keep;
		limits.budget = &budget;
		CHECK_EQ(Json::parse("\"\\ud800\"", limits).as_string(), "\xED\xA0\x80");
	}
}

TEST(json_number_parse, "JSON: 数値の解析は JSON.parse と同じ値で、ロケールに依らない") {
	//範囲外は JSON.parse と同じく、大きすぎれば ±Infinity、小さすぎれば ±0
	const double inf = std::numeric_limits<double>::infinity();
	CHECK(Json::parse("1e400").as_number() == inf);
	CHECK(Json::parse("-1e400").as_number() == -inf);
	CHECK(Json::parse("0.1e310").as_number() == inf);
	CHECK(Json::parse("1.7976931348623159e308").as_number() == inf);
	CHECK(Json::parse("1e99999999999999999999").as_number() == inf);
	CHECK(Json::parse("0.00000000000000000001e99999999999999999999").as_number() == inf);
	CHECK(Json::parse("1.7976931348623157e308").as_number() == (std::numeric_limits<double>::max)());
	const double tiny[] = { Json::parse("1e-400").as_number(), Json::parse("100e-330").as_number(), Json::parse("1e-99999999999999999999").as_number(),
		Json::parse("123456789e-335").as_number() };
	for (const double t : tiny) CHECK(t == 0 && !std::signbit(t));
	CHECK(Json::parse("-1e-400").as_number() == 0 && std::signbit(Json::parse("-1e-400").as_number()));
	CHECK(Json::parse("-0").as_number() == 0 && std::signbit(Json::parse("-0").as_number()));
	CHECK(Json::parse("0e99999999").as_number() == 0);
	//非正規化数は 0 にしない
	CHECK(Json::parse("5e-324").as_number() == std::numeric_limits<double>::denorm_min());
	CHECK(Json::parse("[1e400,-1e400,1e-400]").dump() == "[null,null,0]");
	CHECK_EQ(Json::parse("123456789012345678901234567890").dump(), "1.2345678901234568e+29");
	CHECK_EQ(Json::parse("0.1").dump(), "0.1");
	CHECK_EQ(Json::parse("1E2").dump(), "100");
	CHECK_EQ(Json::parse("2.5e-3").dump(), "0.0025");

	//小数点が "," のロケールでも読み書きが往復する (strtod は "1.5" を 1 と読んでいた)。ロケールが無い環境では確かめられない
	const char* saved = std::setlocale(LC_NUMERIC, nullptr);
	const std::string restore = saved ? saved : "C";
	const char* const comma_locales[] = { "de_DE.UTF-8", "de_DE.utf8", "de_DE", "German_Germany.1252", "de-DE" };
	bool switched = false;
	for (const char* name : comma_locales) {
		if (std::setlocale(LC_NUMERIC, name)) {
			switched = true;
			break;
		}
	}
	const double comma_value = switched ? Json::parse("1.5").as_number() : 1.5;
	const std::string comma_text = switched ? Json::parse("[0.25,1e-7]").dump() : "[0.25,1e-7]";
	std::setlocale(LC_NUMERIC, restore.c_str());
	CHECK(comma_value == 1.5);
	CHECK_EQ(comma_text, "[0.25,1e-7]");
}

TEST(json_object_index, "JSON: キーの多いオブジェクトも重複は後勝ちで最初の位置、出力はキーの順の規則どおり") {
	std::string text = "{";
	for (int i = 0; i < 2000; ++i) {
		if (i != 0) text += ",";
		text += "\"k" + std::to_string(i) + "\":" + std::to_string(i);
	}
	text += ",\"k500\":-1,\"k0\":-2,\"k1999\":-3}";
	const Json parsed = Json::parse(text);
	CHECK_EQ(parsed.members().size(), 2000u);
	CHECK_EQ(parsed.members()[0].first, "k0");
	CHECK(parsed.members()[0].second.as_number() == -2);
	CHECK_EQ(parsed.members()[500].first, "k500");
	CHECK(parsed.members()[500].second.as_number() == -1);
	CHECK(parsed.members()[1999].second.as_number() == -3);
	CHECK(parsed.at("k1234").as_number() == 1234);
	//前置きが同じキー、空のキー、他のキーの前置きになるキーも別のキーとして区別する
	CHECK_EQ(Json::parse("{\"ab\":1,\"a\":2,\"\":3,\"abc\":4,\"a\":5,\"\":6}").dump(), "{\"ab\":1,\"a\":5,\"\":6,\"abc\":4}");
}
