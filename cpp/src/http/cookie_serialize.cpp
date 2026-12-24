// Domain: http-server
//Set-Cookie の値を組み立てる (hono/cookie 4.13 の serialize と同じ属性順と検査)
#include "portus/http_cookie.hpp"

#include <stdexcept>
#include <string>

#include "portus/util.hpp"

namespace portus {

namespace {

constexpr std::int64_t kMaxCookieAgeSeconds = 34560000;	//400 日

//RFC 7230 の token (hono の validCookieNameRegEx)
bool is_token(std::string_view s) {
	if (s.empty()) return false;
	for (const char ch : s) {
		const unsigned char c = static_cast<unsigned char>(ch);
		const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
			|| c == '!' || c == '#' || c == '$' || c == '%' || c == '&' || c == '\'' || c == '*' || c == '+'
			|| c == '-' || c == '.' || c == '^' || c == '_' || c == '`' || c == '|' || c == '~';
		if (!ok) return false;
	}
	return true;
}

//hono は ';' CR LF を拒否する。ヘッダの分割につながる他の制御文字もここで止める
void check_attribute(std::string_view value, const char* what) {
	for (const char ch : value) {
		const unsigned char c = static_cast<unsigned char>(ch);
		if (c == ';' || c < 0x20 || c == 0x7F) {
			throw std::invalid_argument(std::string("cookie ") + what + " must not contain ';' or control characters");
		}
	}
}

void check_prefix_rules(std::string_view name, const SetCookieOptions& options) {
	if (starts_with(name, "__Secure-") && !options.secure) {
		throw std::invalid_argument("__Secure- cookie must have the Secure attribute");
	}
	if (!starts_with(name, "__Host-")) return;
	if (!options.secure) throw std::invalid_argument("__Host- cookie must have the Secure attribute");
	if (options.path != "/") throw std::invalid_argument("__Host- cookie must have Path=/");
	if (!options.domain.empty()) throw std::invalid_argument("__Host- cookie must not have a Domain attribute");
}

const char* same_site_text(CookieSameSite same_site) {
	switch (same_site) {
	case CookieSameSite::strict: return "Strict";
	case CookieSameSite::lax: return "Lax";
	case CookieSameSite::none: return "None";
	case CookieSameSite::unspecified: break;
	}
	return nullptr;
}

}

std::string set_cookie_header(std::string_view name, std::string_view value, const SetCookieOptions& options) {
	if (!is_token(name)) throw std::invalid_argument("invalid cookie name");
	if (!utf8_valid(value)) throw std::invalid_argument("cookie value must be UTF-8");
	check_prefix_rules(name, options);
	check_attribute(options.domain, "domain");
	check_attribute(options.path, "path");
	if (options.max_age && *options.max_age > kMaxCookieAgeSeconds) {
		throw std::invalid_argument("cookie Max-Age must not be greater than 400 days (34560000 seconds)");
	}

	std::string out(name);
	out += '=';
	out += percent_encode_component(value);
	//負の Max-Age は hono と同じく出さない
	if (options.max_age && *options.max_age >= 0) out += "; Max-Age=" + std::to_string(*options.max_age);
	if (!options.domain.empty()) out += "; Domain=" + options.domain;
	if (!options.path.empty()) out += "; Path=" + options.path;
	if (options.http_only) out += "; HttpOnly";
	if (options.secure) out += "; Secure";
	if (const char* same_site = same_site_text(options.same_site)) {
		out += "; SameSite=";
		out += same_site;
	}
	return out;
}

std::string delete_cookie_header(std::string_view name, const SetCookieOptions& options) {
	SetCookieOptions removal = options;
	removal.max_age = 0;
	return set_cookie_header(name, "", removal);
}

}
