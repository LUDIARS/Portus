// Domain: web-source
#include "portus/web/charset/decode.hpp"
#include "portus/web/net/declared_charset.hpp"

#include "check_text.hpp"

using portus::web::charset::decode;
using portus::web::net::declared_charset;

namespace {

std::string decoded(std::string_view bytes, std::string_view label) {
	return decode(bytes, label).value_or("(知らない名前)");
}

}

//期待値は Node の TextDecoder の結果
TEST(decode_japanese, "文字コード: 日本語の 3 つ") {
	CHECK_STR(decoded("\x93\xfa\x96\x7b\x8c\xea\x87\x40\x81\x60\xb1\xfa\x40\\~", "shift_jis"), "日本語①～ｱⅰ\\~");
	CHECK_STR(decoded("\xf0\x40\xf9\xfc", "x-sjis"), "\uE000\uE757");
	CHECK_STR(decoded("\x81", "sjis"), "\uFFFD");
	CHECK_STR(decoded("\xc6\xfc\xcb\xdc\xb8\xec\x8e\xb1\xad\xa1", "euc-jp"), "日本語ｱ①");
	CHECK_STR(decoded("\x1b$B$\"\x1b(BA\x1b(J\\~\x1b(I1\x1b(B", "iso-2022-jp"), "あA¥‾ｱ");
}

TEST(decode_others, "文字コード: Unicode と 1 バイトのもの") {
	CHECK_STR(decoded("\xef\xbb\xbf\xe3\x81\x82\xff", "utf8"), "あ\uFFFD");
	CHECK_STR(decoded(std::string_view("\xff\xfe\x42\x30\x3d\xd8\x00\xde\x3d\xd8", 10), "utf-16"), "あ😀\uFFFD");
	CHECK_STR(decoded(std::string_view("\x30\x42\x00", 3), "utf-16be"), "あ\uFFFD");
	CHECK_STR(decoded("caf\xe9\x80", "iso-8859-1"), "café€");
	CHECK_STR(decoded("\xf0\xd2", "koi8-r"), "Пр");
	CHECK(!decode("x", "no-such"));
	CHECK(!decode("x", "gbk"));
	CHECK(!decode("x", ""));
}

TEST(declared_charset_sources, "文字コードの名前: 見出し・meta・XML 宣言の順") {
	CHECK_STR(declared_charset("text/html; Charset = \"Shift_JIS\"", "<meta charset=euc-jp>"), "shift_jis");
	CHECK_STR(declared_charset("text/html; charset=", "<META http-equiv=x content='text/html; CHARSET=EUC-JP'>"), "euc-jp");
	CHECK_STR(declared_charset("", "<meta charset=a><meta charset=b>"), "a");
	CHECK_STR(declared_charset("", "<meta charset=a data-charset='b'>"), "b");
	CHECK_STR(declared_charset("", "<metacharset=a><meta name=x>charset=b"), "utf-8");
	CHECK_STR(declared_charset("", "<?xml version='1.0' encoding='EUC-JP'?>"), "euc-jp");
	CHECK_STR(declared_charset("", std::string(2048, ' ') + "<meta charset=late>"), "utf-8");
}
