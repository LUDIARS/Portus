// Domain: http-server
//要求の Cookie ヘッダを読む (hono/cookie 4.13 の parse と同じ規則)
#include "portus/http_cookie.hpp"

#include <algorithm>

#include "portus/util.hpp"

namespace portus {

namespace {

//hono の trimCookieWhitespace: 空白とタブだけを除く
std::string_view trim_cookie_whitespace(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	return s;
}

//名前: /^[!#-:<>-[\]-~]+$/ (hono の relaxedCookieNameRegEx)
bool is_cookie_name(std::string_view name) {
	if (name.empty()) return false;
	for (const char ch : name) {
		const unsigned char c = static_cast<unsigned char>(ch);
		const bool ok = c == '!' || (c >= '#' && c <= ':') || c == '<' || (c >= '>' && c <= '[') || (c >= ']' && c <= '~');
		if (!ok) return false;
	}
	return true;
}

//値: /^[ !#-:<-[\]-~]*$/ (hono の validCookieValueRegEx)
bool is_cookie_value(std::string_view value) {
	for (const char ch : value) {
		const unsigned char c = static_cast<unsigned char>(ch);
		const bool ok = c == ' ' || c == '!' || (c >= '#' && c <= ':') || (c >= '<' && c <= '[') || (c >= ']' && c <= '~');
		if (!ok) return false;
	}
	return true;
}

bool is_hex(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

//%XX が続く長さ (3 の倍数)。pos が %XX で始まらなければ 0
std::size_t percent_run_length(std::string_view s, std::size_t pos) {
	std::size_t end = pos;
	while (end + 2 < s.size() && s[end] == '%' && is_hex(s[end + 1]) && is_hex(s[end + 2])) end += 3;
	return end - pos;
}

//hono の tryDecodeURIComponent。全体の decodeURIComponent が失敗したら、%XX の連なりごとに復号し、失敗した連なりは元のまま残す
std::string try_decode_uri_component(std::string_view s) {
	if (s.find('%') == std::string_view::npos) return std::string(s);
	std::string whole;
	if (percent_decode_strict(s, whole)) return whole;

	std::string out;
	out.reserve(s.size());
	std::size_t i = 0;
	while (i < s.size()) {
		const std::size_t run = percent_run_length(s, i);
		if (run == 0) {
			out.push_back(s[i]);
			++i;
			continue;
		}
		const std::string_view piece = s.substr(i, run);
		std::string decoded;
		if (percent_decode_strict(piece, decoded)) out += decoded;
		else out.append(piece.data(), piece.size());
		i += run;
	}
	return out;
}

//only が空でなければその名前だけを探し、最初に採れたところで止める
std::map<std::string, std::string> scan_cookies(std::string_view header, std::string_view only) {
	std::map<std::string, std::string> out;
	std::size_t start = 0;
	while (start <= header.size()) {
		const std::size_t end = std::min(header.find(';', start), header.size());
		const std::string_view pair = header.substr(start, end - start);
		start = end + 1;

		const std::size_t eq = pair.find('=');
		if (eq == std::string_view::npos) continue;
		const std::string_view name = trim_cookie_whitespace(pair.substr(0, eq));
		if (!only.empty() && name != only) continue;
		if (!is_cookie_name(name) || out.count(std::string(name)) != 0) continue;

		std::string_view value = trim_cookie_whitespace(pair.substr(eq + 1));
		//JS の startsWith('"') && endsWith('"') は 1 文字の '"' でも真で、slice(1, -1) は空になる
		if (!value.empty() && value.front() == '"' && value.back() == '"') {
			value = value.size() >= 2 ? value.substr(1, value.size() - 2) : std::string_view();
		}
		if (!is_cookie_value(value)) continue;

		out.emplace(std::string(name), try_decode_uri_component(value));
		if (!only.empty()) break;
	}
	return out;
}

std::string join_cookie_headers(const Headers& headers) {
	std::string joined;
	bool first = true;
	for (const auto& kv : headers.all()) {
		if (kv.first != "cookie") continue;
		if (!first) joined += "; ";
		joined += kv.second;
		first = false;
	}
	return joined;
}

}

std::map<std::string, std::string> parse_cookies(std::string_view cookie_header) {
	return scan_cookies(cookie_header, {});
}

std::map<std::string, std::string> parse_cookies(const Headers& headers) {
	return parse_cookies(join_cookie_headers(headers));
}

std::optional<std::string> get_cookie(std::string_view cookie_header, std::string_view name) {
	//hono と同じく、名前が部分文字列としても無ければ読まない
	if (name.empty() || cookie_header.find(name) == std::string_view::npos) return std::nullopt;
	std::map<std::string, std::string> found = scan_cookies(cookie_header, name);
	const auto it = found.find(std::string(name));
	if (it == found.end()) return std::nullopt;
	return std::move(it->second);
}

std::optional<std::string> get_cookie(const Headers& headers, std::string_view name) {
	return get_cookie(join_cookie_headers(headers), name);
}

}
