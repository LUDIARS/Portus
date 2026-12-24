// Domain: web-source
#include "portus/web/text/coerce.hpp"
#include "portus/web/text/grouped_number.hpp"
#include "portus/web/text/lower_case.hpp"
#include "portus/web/text/nfkc.hpp"
#include "portus/web/text/text.hpp"

#include <cmath>

#include "check_text.hpp"

using namespace portus::web;
using portus::Json;

//期待値は Node 22 の String(x) / Number(x)
TEST(js_to_string, "String(x): 配列・オブジェクト・数") {
	CHECK_STR(js::to_string(Json::parse("[1,null,[2,3],\"a\",{}]")), "1,,2,3,a,[object Object]");
	CHECK_STR(js::to_string(Json(1e21)), "1e+21");
	CHECK_STR(js::to_string(Json(-0.0)), "0");
	CHECK_STR(js::to_string(Json(true)), "true");
	CHECK_STR(js::to_string(Json()), "null");
}

TEST(js_to_number, "Number(x): 文字列・配列・null") {
	CHECK_EQ(js::to_number(Json(" 0x10 ")), 16);
	CHECK_EQ(js::to_number(Json("")), 0);
	CHECK_EQ(js::to_number(Json()), 0);
	CHECK_EQ(js::to_number(Json::parse("[7]")), 7);
	CHECK(std::isnan(js::to_number(Json::parse("{}"))));
	CHECK(std::isnan(js::to_number(Json("7px"))));
}

TEST(js_truthy, "真と見なすもの") {
	for (const char* text : { "\"0\"", "[]", "{}", "-1", "true" }) CHECK(js::truthy(Json::parse(text)));
	for (const char* text : { "\"\"", "0", "null", "false" }) CHECK(!js::truthy(Json::parse(text)));
}

TEST(js_slice_units, "slice: UTF-16 の単位で数え、文字を割らない") {
	CHECK_STR(js::slice_units("aあ\U0001F600b", 3), "aあ");
	CHECK_STR(js::slice_units("aあ\U0001F600b", 4), "aあ\U0001F600");
	CHECK_STR(js::slice_units("ab", 9), "ab");
}

TEST(js_nfkc_marks, "NFKC: 結合文字が続くときは、決まった順に並べ直してから 1 文字にする") {
	CHECK_STR(js::nfkc("o\u0302\u0323"), "\u1ED9");
	CHECK_STR(js::nfkc("a\u0315\u0300\u05AE\u0300"), "\u00E0\u05AE\u0300\u0315");
	CHECK_STR(js::nfkc("\u1112\u1161\u11AB"), "한");
	CHECK_STR(js::nfkc("\u0301e"), "\u0301e");
}

TEST(js_nfkc_forms, "NFKC: 全角・半角・組文字をそろえる") {
	CHECK_STR(js::nfkc("ＡＢＣ１２３ ｶﾞｷﾞ ㍿ ① ﬁ"), "ABC123 ガギ 株式会社 1 fi");
}

TEST(js_lower_case, "toLowerCase: 英字の外の文字も小文字にする") {
	CHECK_STR(js::to_lower_case("ABCＡＢＣ Ä Ÿ Σ Ж Ⅳ Ω K ǅ 𐐀 あ ß"), "abcａｂｃ ä ÿ σ ж ⅳ ω k ǆ 𐐨 あ ß");
	CHECK_STR(js::to_lower_case("İ"), "i\u0307");
}

TEST(js_grouped_number, "toLocaleString: 3 桁ごとに区切る") {
	CHECK_STR(js::grouped_number(0), "0");
	CHECK_STR(js::grouped_number(1234567), "1,234,567");
	CHECK_STR(js::grouped_number(-1000), "-1,000");
}
