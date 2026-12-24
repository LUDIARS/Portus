// Domain: http-server
#pragma once
//Cookie ヘッダの解析と Set-Cookie の組み立て。hono/cookie 4.13 (getCookie / setCookie / deleteCookie) と同じ規則
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "portus/http_message.hpp"

namespace portus {

//Cookie ヘッダの値を名前 → 値にする。
//  ';' で区切り、'=' の無い区切りは捨てる。名前と値は前後の空白とタブだけを除く。
//  名前は [!#-:<>-[\]-~]+ のものだけ、値は両端の '"' を 1 組外した後に [ !#-:<-[\]-~]* のものだけを採る。
//  同じ名前は最初に採れたものが勝つ (値が不正で捨てた出現は数えない)。
//  値に '%' があれば decodeURIComponent で復号し、失敗したら %XX の連なりごとに復号を試して失敗した連なりはそのまま残す (hono の tryDecode)
std::map<std::string, std::string> parse_cookies(std::string_view cookie_header);
//要求の cookie ヘッダが複数あれば "; " でつないでから読む (Node の http と同じ連結)
std::map<std::string, std::string> parse_cookies(const Headers& headers);

//1 つの名前だけを読む。parse_cookies の結果からその名前を引くのと同じ値になる。空の名前は常に無し
std::optional<std::string> get_cookie(std::string_view cookie_header, std::string_view name);
std::optional<std::string> get_cookie(const Headers& headers, std::string_view name);

enum class CookieSameSite { unspecified, strict, lax, none };

//Set-Cookie の属性。違反は set_cookie_header が std::invalid_argument で知らせる (hono も例外を投げる)。
//  Expires・Priority・Partitioned は呼び出し元 (Aedilis) が使わないので持たない
struct SetCookieOptions {
	std::optional<std::int64_t> max_age;		//秒。負なら出さない。34560000 (400 日) を超えると例外
	std::string domain;							//空なら出さない
	std::string path = "/";						//空なら出さない
	bool http_only = false;
	bool secure = false;
	CookieSameSite same_site = CookieSameSite::unspecified;
};

//"<name>=<encodeURIComponent(value)>" に属性を Max-Age, Domain, Path, HttpOnly, Secure, SameSite の順で付ける (hono の serialize の順)。
//  名前は RFC 7230 の token ([A-Za-z0-9!#$%&'*+.^_`|~-]+) だけ。値は UTF-8 であること (encodeURIComponent が ';' CR LF なども符号化する)。
//  __Secure- で始まる名前は secure、__Host- で始まる名前は secure・path "/"・domain なしが必要。
//  domain と path は ';' と制御文字 (CR LF を含む) を含められない
std::string set_cookie_header(std::string_view name, std::string_view value, const SetCookieOptions& options = {});

//値を空、Max-Age=0 にした Set-Cookie (hono の deleteCookie)。他の属性は options のまま
std::string delete_cookie_header(std::string_view name, const SetCookieOptions& options = {});

}
