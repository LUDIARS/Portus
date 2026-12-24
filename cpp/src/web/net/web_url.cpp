// Domain: web-source
#include "portus/web/net/web_url.hpp"

#include <algorithm>
#include <cstddef>

#include "portus/util.hpp"

#include "portus/web/net/host_name.hpp"

namespace portus::web::net {

namespace {

struct Span {
	std::size_t start = 0;
	std::size_t end = 0;
};

bool is_slash(char c) {
	return c == '/' || c == '\\';
}

//"https:" (小文字)。スキームが無ければ nullopt
std::optional<std::string> scheme_of(std::string_view text) {
	const std::size_t start = text.find_first_not_of(" \t\r\n\f");
	const std::size_t end = text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+-.", std::min(start, text.size()));
	if (end == std::string_view::npos || end == start || text[end] != ':') return std::nullopt;
	const char first = text[start];
	if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z'))) return std::nullopt;
	return portus::to_lower(text.substr(start, end - start + 1));
}

//"scheme://user@host:port/" か "//host/" の host の範囲。どちらでもなければ nullopt
std::optional<Span> host_span(std::string_view text) {
	std::size_t at = 0;
	while (at < text.size() && static_cast<unsigned char>(text[at]) <= 0x20) ++at;
	const std::size_t mark = text.find_first_of(":/\\?#", at);
	if (mark != std::string_view::npos && text[mark] == ':') at = mark + 1;
	if (at + 1 >= text.size() || !is_slash(text[at]) || !is_slash(text[at + 1])) return std::nullopt;
	while (at < text.size() && is_slash(text[at])) ++at;
	const std::size_t end = std::min(text.find_first_of("/\\?#", at), text.size());
	const std::string_view authority = text.substr(at, end - at);
	const std::size_t user = authority.rfind('@');
	const std::size_t start = user == std::string_view::npos ? 0 : user + 1;
	const std::size_t port = authority.find(':', start);
	return Span{ at + start, at + std::min(port, authority.size()) };
}

//ホスト名が ASCII でなければ、ASCII の名前に置き換える。できなければ元のまま (あとの解釈で断られる)
std::string with_ascii_host(std::string_view text) {
	const std::optional<Span> span = host_span(text);
	if (!span) return std::string(text);
	const std::string host = url::percent_decode(text.substr(span->start, span->end - span->start));
	if (std::ranges::all_of(host, [](char c) { return static_cast<unsigned char>(c) < 0x80; })) return std::string(text);
	const std::optional<std::string> ascii = ascii_host_name(host);
	if (!ascii) return std::string(text);
	return std::string(text.substr(0, span->start)) + *ascii + std::string(text.substr(span->end));
}

}

std::optional<WebUrl> parse_web_url(std::string_view text) {
	return url::parse(with_ascii_host(text));
}

std::optional<WebUrl> resolve_web_url(std::string_view reference, const WebUrl& base) {
	const std::string text = with_ascii_host(reference);
	const std::optional<std::string> scheme = scheme_of(text);
	if (!scheme) return url::resolve(text, base);
	//"http:a/b" は、同じスキームのページの中では相対。それ以外のスキーム付きは絶対なので、解釈できなければ失敗にする
	const std::string_view rest = std::string_view(text).substr(text.find(':') + 1);
	const bool relative = base.special && *scheme == base.protocol && !(rest.size() > 1 && is_slash(rest[0]) && is_slash(rest[1]));
	return relative ? url::resolve(rest, base) : url::parse(text);
}

std::string host_name_of(std::string_view text) {
	const std::optional<WebUrl> url = parse_web_url(text);
	return url ? url->hostname : "";
}

bool has_web_scheme(std::string_view text) {
	return text.starts_with("https://") || text.starts_with("http://");
}

bool is_http(const WebUrl& url) {
	return url.protocol == "http:" || url.protocol == "https:";
}

}
