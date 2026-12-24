// Domain: http-server
//静的配信の Content-Type。hono/utils/mime の表 (hono 4.13) から Aedilis が配る拡張子だけを写す
#include "portus/http_static.hpp"

#include <array>
#include <utility>

#include "portus/util.hpp"

namespace portus {

namespace {

constexpr std::array<std::pair<std::string_view, std::string_view>, 10> kStaticTypes = { {
	{ "css", "text/css; charset=utf-8" },
	{ "html", "text/html; charset=utf-8" },
	{ "ico", "image/x-icon" },
	{ "js", "text/javascript; charset=utf-8" },
	{ "json", "application/json" },
	{ "map", "application/json" },
	{ "png", "image/png" },
	{ "svg", "image/svg+xml; charset=utf-8" },
	{ "txt", "text/plain; charset=utf-8" },
	{ "webmanifest", "application/manifest+json" },
} };

bool is_alnum(char c) {
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

}

//hono の getMimeType: /\.([a-zA-Z0-9]+?)$/ の拡張子を小文字にして引く
std::optional<std::string> static_content_type(std::string_view path) {
	const std::size_t dot = path.rfind('.');
	if (dot == std::string_view::npos || dot + 1 == path.size()) return std::nullopt;
	const std::string_view extension = path.substr(dot + 1);
	for (const char c : extension) {
		if (!is_alnum(c)) return std::nullopt;
	}
	const std::string lower = to_lower(extension);
	for (const auto& entry : kStaticTypes) {
		if (entry.first == lower) return std::string(entry.second);
	}
	return std::nullopt;
}

}
