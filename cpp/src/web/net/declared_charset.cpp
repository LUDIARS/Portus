// Domain: web-source
#include "portus/web/net/declared_charset.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>

#include "portus/util.hpp"

namespace portus::web::net {

namespace {

constexpr std::size_t kBodyPrefixBytes = 2048;
constexpr std::string_view kCharset = "charset";
constexpr std::string_view kHeaderStops = ";\"'";		//見出しの値の終わり (空白も)
constexpr std::string_view kMetaStops = "\"'/>";

//本文は 1 バイトずつの文字として見る。0xA0 は Latin-1 の空白
bool is_space(char c) {
	return c == ' ' || (c >= '\t' && c <= '\r') || c == '\xA0';
}

std::size_t skip_spaces(std::string_view text, std::size_t at) {
	while (at < text.size() && is_space(text[at])) ++at;
	return at;
}

std::optional<std::string> until(std::string_view text, std::size_t start, std::string_view stops) {
	std::size_t end = start;
	while (end < text.size() && !is_space(text[end]) && stops.find(text[end]) == std::string_view::npos) ++end;
	return end > start ? std::optional(std::string(text.substr(start, end - start))) : std::nullopt;
}

//at の "charset" の後ろの =値
std::optional<std::string> charset_value(std::string_view text, std::size_t at, std::string_view stops) {
	at = skip_spaces(text, at + kCharset.size());
	if (at >= text.size() || text[at] != '=') return std::nullopt;
	at = skip_spaces(text, at + 1);
	if (at < text.size() && (text[at] == '"' || text[at] == '\'')) ++at;
	return until(text, at, stops);
}

//lower は text を小文字にしたもの
std::optional<std::string> header_charset(std::string_view text) {
	const std::string lower = portus::to_lower(text);
	for (std::size_t at = lower.find(kCharset); at != std::string::npos; at = lower.find(kCharset, at + 1)) {
		if (auto value = charset_value(text, at, kHeaderStops)) return value;
	}
	return std::nullopt;
}

//1 つのタグに 2 つ書いてあれば、後のもの
std::optional<std::string> meta_charset(std::string_view text, std::string_view lower) {
	constexpr std::string_view kTag = "<meta";
	for (std::size_t tag = lower.find(kTag); tag != std::string_view::npos; tag = lower.find(kTag, tag + 1)) {
		const std::size_t first = tag + kTag.size() + 1;		//"<meta" との間に 1 文字は要る
		const std::size_t end = std::min(lower.find('>', first - 1), lower.size());
		for (std::size_t at = lower.rfind(kCharset, end); at != std::string_view::npos && at >= first && at < end; at = lower.rfind(kCharset, at - 1)) {
			if (auto value = charset_value(text, at, kMetaStops)) return value;
		}
	}
	return std::nullopt;
}

std::optional<std::string> xml_encoding(std::string_view text, std::string_view lower) {
	constexpr std::string_view kDeclaration = "<?xml";
	constexpr std::string_view kName = "encoding=";
	const std::size_t tag = lower.find(kDeclaration);
	if (tag == std::string_view::npos) return std::nullopt;
	const std::size_t first = tag + kDeclaration.size() + 1;
	const std::size_t end = std::min(lower.find('>', first - 1), lower.size());
	const std::size_t at = lower.rfind(kName, end);
	if (at == std::string_view::npos || at < first || at >= end) return std::nullopt;
	const std::size_t quote = at + kName.size();
	if (quote >= text.size() || (text[quote] != '"' && text[quote] != '\'')) return std::nullopt;
	const std::size_t close = std::min(text.find_first_of("\"'", quote + 1), text.size());
	return close > quote + 1 ? std::optional(std::string(text.substr(quote + 1, close - quote - 1))) : std::nullopt;
}

}

std::string declared_charset(std::string_view content_type, std::string_view body) {
	std::optional<std::string> found = header_charset(content_type);
	if (!found) {
		const std::string_view prefix = body.substr(0, kBodyPrefixBytes);
		const std::string lower = portus::to_lower(prefix);
		found = meta_charset(prefix, lower);
		if (!found) found = xml_encoding(prefix, lower);
	}
	return portus::to_lower(portus::trim(found.value_or("utf-8")));
}

}
