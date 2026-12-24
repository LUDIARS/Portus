// Domain: http-server
#include "test.hpp"
#include "../src/http/http_date.hpp"
#include "portus/http_cookie.hpp"

#include <string>

using portus::CookieSameSite;
using portus::SetCookieOptions;

namespace {

//1445412480000 = 2015-10-21T07:28:00Z (水曜)
constexpr std::int64_t kSampleMs = 1445412480000;

SetCookieOptions host_session(std::int64_t max_age) {
	SetCookieOptions o;
	o.max_age = max_age;
	o.path = "/";
	o.http_only = true;
	o.secure = true;
	o.same_site = CookieSameSite::strict;
	return o;
}

}

TEST(cookie_parse_basic, "cookie: parse splits on ';' and trims only spaces and tabs") {
	const auto c = portus::parse_cookies(" a=1;b = 2 ;\tc=\t3\t; noequals; =empty");
	CHECK_EQ(c.size(), 3U);
	CHECK_EQ(c.at("a"), "1");
	CHECK_EQ(c.at("b"), "2");
	CHECK_EQ(c.at("c"), "3");
	CHECK(portus::parse_cookies("").empty());
}

TEST(cookie_parse_first_valid_wins, "cookie: the first valid occurrence of a name wins") {
	CHECK_EQ(portus::parse_cookies("a=1; a=2").at("a"), "1");
	//値が不正 ('\\' は値に使えない) な出現は数えず、後の有効な値を採る
	CHECK_EQ(portus::parse_cookies("a=x\\y; a=ok").at("a"), "ok");
	CHECK_EQ(portus::get_cookie("a=x\\y; a=ok; a=late", "a").value_or(""), "ok");
}

TEST(cookie_parse_quotes_and_charset, "cookie: quotes are stripped and the hono name/value character sets apply") {
	CHECK_EQ(portus::parse_cookies("q=\"hello\"").at("q"), "hello");
	CHECK_EQ(portus::parse_cookies("q=\"\"").at("q"), "");
	//JS の slice(1, -1) と同じく、'"' 1 文字は空になる
	CHECK_EQ(portus::parse_cookies("q=\"").at("q"), "");
	CHECK(portus::parse_cookies("q=a\"b").empty());
	//値には ',' '=' 空白を使える
	CHECK_EQ(portus::parse_cookies("a=1, b=2").at("a"), "1, b=2");
	//名前の空白・'"'・'\\'、非 ASCII は捨てる
	const auto c = portus::parse_cookies("a b=1; \"q\"=2; x\\y=3; \xC3\xA9=4; ok=5; v=\xC3\xA9");
	CHECK_EQ(c.size(), 1U);
	CHECK_EQ(c.at("ok"), "5");
	//名前には ':' '<' '>' '[' ']' などの緩い文字を使える (hono の relaxedCookieNameRegEx)
	CHECK_EQ(portus::parse_cookies("a:b<c>[d]=1").at("a:b<c>[d]"), "1");
}

TEST(cookie_parse_percent_decode, "cookie: values are decodeURIComponent'ed with the hono tryDecode fallback") {
	CHECK_EQ(portus::parse_cookies("t=%E3%81%82").at("t"), "\xE3\x81\x82");
	CHECK_EQ(portus::parse_cookies("t=a%20b%3Bc").at("t"), "a b;c");
	//全体の復号に失敗したら %XX の連なりごとに試し、失敗した連なりはそのまま残す
	CHECK_EQ(portus::parse_cookies("t=%E3%81%82-%FF").at("t"), "\xE3\x81\x82-%FF");
	CHECK_EQ(portus::parse_cookies("t=%E3%81%82%FF").at("t"), "%E3%81%82%FF");
	CHECK_EQ(portus::parse_cookies("t=%zz%41").at("t"), "%zzA");
	CHECK_EQ(portus::parse_cookies("t=100%").at("t"), "100%");
}

TEST(cookie_get_and_headers, "cookie: get_cookie and the Headers overloads join cookie headers with '; '") {
	const std::string header = "x=1; __Host-aedilis_meeting_session=abc; cernere_token=v4.public.tok";
	CHECK_EQ(portus::get_cookie(header, "__Host-aedilis_meeting_session").value_or(""), "abc");
	CHECK_EQ(portus::get_cookie(header, "cernere_token").value_or(""), "v4.public.tok");
	CHECK(!portus::get_cookie(header, "missing").has_value());
	CHECK(!portus::get_cookie(header, "").has_value());
	//名前が別の名前の一部でも取り違えない
	CHECK(!portus::get_cookie("xa=1", "a").has_value());

	portus::Headers headers;
	headers.add("Cookie", "a=1");
	headers.add("cookie", "b=2; a=3");
	const auto all = portus::parse_cookies(headers);
	CHECK_EQ(all.size(), 2U);
	CHECK_EQ(all.at("a"), "1");
	CHECK_EQ(all.at("b"), "2");
	CHECK_EQ(portus::get_cookie(headers, "b").value_or(""), "2");
	CHECK(!portus::get_cookie(portus::Headers(), "a").has_value());
}

TEST(cookie_set_aedilis_forms, "cookie: Set-Cookie matches the hono output Aedilis relies on") {
	CHECK_EQ(portus::set_cookie_header("__Host-aedilis_login_nonce", "n0nce_-", host_session(300)),
		"__Host-aedilis_login_nonce=n0nce_-; Max-Age=300; Path=/; HttpOnly; Secure; SameSite=Strict");
	CHECK_EQ(portus::delete_cookie_header("__Host-aedilis_meeting_session", host_session(900)),
		"__Host-aedilis_meeting_session=; Max-Age=0; Path=/; HttpOnly; Secure; SameSite=Strict");

	SetCookieOptions device;
	device.max_age = 15552000;
	device.path = "/api/meetings";
	device.http_only = true;
	device.secure = true;
	device.same_site = CookieSameSite::lax;
	CHECK_EQ(portus::set_cookie_header("aedilis_meeting_device", "6f1c2a8e-0000-4000-8000-000000000000.secret", device),
		"aedilis_meeting_device=6f1c2a8e-0000-4000-8000-000000000000.secret; Max-Age=15552000; Path=/api/meetings; HttpOnly; Secure; SameSite=Lax");
	device.secure = false;
	CHECK_EQ(portus::delete_cookie_header("aedilis_meeting_device", device),
		"aedilis_meeting_device=; Max-Age=0; Path=/api/meetings; HttpOnly; SameSite=Lax");
}

TEST(cookie_set_attribute_order, "cookie: attributes follow the hono order and values are encodeURIComponent'ed") {
	SetCookieOptions o;
	o.max_age = 10;
	o.domain = "example.com";
	o.path = "/p";
	o.http_only = true;
	o.secure = true;
	o.same_site = CookieSameSite::none;
	CHECK_EQ(portus::set_cookie_header("n", "a b;c\r\n\xE3\x81\x82", o),
		"n=a%20b%3Bc%0D%0A%E3%81%82; Max-Age=10; Domain=example.com; Path=/p; HttpOnly; Secure; SameSite=None");

	SetCookieOptions bare;
	bare.path = "";
	CHECK_EQ(portus::set_cookie_header("n", "v", bare), "n=v");
	CHECK_EQ(portus::set_cookie_header("n", "v"), "n=v; Path=/");
	bare.max_age = -1;	//負の Max-Age は出さない
	CHECK_EQ(portus::set_cookie_header("n", "v", bare), "n=v");
	bare.max_age = 34560000;
	CHECK_EQ(portus::set_cookie_header("n", "v", bare), "n=v; Max-Age=34560000");
}

TEST(cookie_set_rejects, "cookie: invalid names, prefixes, attributes and ages throw") {
	CHECK_THROWS(portus::set_cookie_header("", "v"));
	CHECK_THROWS(portus::set_cookie_header("a b", "v"));
	CHECK_THROWS(portus::set_cookie_header("a;b", "v"));
	CHECK_THROWS(portus::set_cookie_header("a=b", "v"));
	CHECK_THROWS(portus::set_cookie_header("a\r\nb", "v"));
	CHECK_THROWS(portus::set_cookie_header("n", "\xFF"));	//UTF-8 でない値

	SetCookieOptions o;
	CHECK_THROWS(portus::set_cookie_header("__Secure-n", "v", o));
	CHECK_THROWS(portus::set_cookie_header("__Host-n", "v", o));
	o.secure = true;
	CHECK_EQ(portus::set_cookie_header("__Secure-n", "v", o), "__Secure-n=v; Path=/; Secure");
	CHECK_EQ(portus::set_cookie_header("__Host-n", "v", o), "__Host-n=v; Path=/; Secure");
	o.path = "/api";
	CHECK_THROWS(portus::set_cookie_header("__Host-n", "v", o));
	o.path = "/";
	o.domain = "example.com";
	CHECK_THROWS(portus::set_cookie_header("__Host-n", "v", o));

	SetCookieOptions attr;
	attr.path = "/a;b";
	CHECK_THROWS(portus::set_cookie_header("n", "v", attr));
	attr.path = "/a\r\nSet-Cookie: x=y";
	CHECK_THROWS(portus::set_cookie_header("n", "v", attr));
	attr.path = "/";
	attr.domain = "a\nb";
	CHECK_THROWS(portus::set_cookie_header("n", "v", attr));

	SetCookieOptions age;
	age.max_age = 34560001;
	CHECK_THROWS(portus::set_cookie_header("n", "v", age));
}

TEST(http_date_format, "http date: matches Date.prototype.toUTCString") {
	CHECK_EQ(portus::detail::http_date(0), "Thu, 01 Jan 1970 00:00:00 GMT");
	CHECK_EQ(portus::detail::http_date(kSampleMs + 999), "Wed, 21 Oct 2015 07:28:00 GMT");
	CHECK_EQ(portus::detail::http_date(951782400000), "Tue, 29 Feb 2000 00:00:00 GMT");
	CHECK_EQ(portus::detail::http_date(253402300799000), "Fri, 31 Dec 9999 23:59:59 GMT");
	//負の時刻は過去側へ丸める
	CHECK_EQ(portus::detail::http_date(-1), "Wed, 31 Dec 1969 23:59:59 GMT");
	CHECK_EQ(portus::detail::http_date(-62198755200000), "Fri, 01 Jan -0001 00:00:00 GMT");
}
