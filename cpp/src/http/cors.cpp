// Domain: http-server
#include "cors.hpp"

#include <stdexcept>

#include <lorica/input_budget.hpp>

#include "portus/util.hpp"

namespace portus::detail {

namespace {

const char* const kAllowOrigin = "access-control-allow-origin";
const char* const kVary = "vary";

bool has_header(const HeaderList& headers, std::string_view lower_name) {
	for (const auto& kv : headers) {
		if (to_lower(kv.first) == lower_name) return true;
	}
	return false;
}

bool varies_by_origin(const HeaderList& headers) {
	for (const auto& kv : headers) {
		if (to_lower(kv.first) == kVary && header_has_token(kv.second, "origin")) return true;
	}
	return false;
}

std::string join_methods(const std::vector<std::string>& methods) {
	std::string out;
	for (const std::string& m : methods) {
		if (!out.empty()) out.push_back(',');
		out += m;
	}
	return out;
}

//"a , b,c" → "a,b,c" (Hono の cors と同じく要素ごとに前後の空白を落として "," で繋ぐ)
//  要素数は外から決まるので、分けて確保する前に予算で数える。超えたら返さない (preflight は通らない側に倒す)
std::optional<std::string> normalize_request_headers(std::string_view requested, std::size_t max_elements) {
	lorica::input_budget budget({ requested.size(), max_elements, max_elements, 0 });
	std::string out;
	out.reserve(requested.size());
	std::size_t start = 0;
	for (;;) {
		const std::size_t comma = requested.find(',', start);
		const std::string_view element = trim(requested.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
		if (!budget.consume(element.size(), 1, 1)) return std::nullopt;
		if (start > 0) out.push_back(',');
		out.append(element.data(), element.size());
		if (comma == std::string_view::npos) return out;
		start = comma + 1;
	}
}

}

void validate_cors_options(const CorsOptions& options) {
	if (options.allow_origin.empty() || !is_valid_header_value(options.allow_origin)) {
		throw std::invalid_argument("invalid CORS allow_origin");
	}
	for (const std::string& m : options.allow_methods) {
		if (m.empty() || !is_valid_header_name(m)) throw std::invalid_argument("invalid CORS method \"" + m + "\"");
	}
}

void add_cors_headers(const CorsOptions& options, HeaderList& headers) {
	if (!has_header(headers, kAllowOrigin)) headers.emplace_back(kAllowOrigin, options.allow_origin);
	if (options.allow_origin != "*" && !varies_by_origin(headers)) headers.emplace_back(kVary, "Origin");
}

Reply cors_preflight(const CorsOptions& options, const Headers& request) {
	Reply reply(204);
	if (!options.allow_methods.empty()) reply.headers.emplace_back("access-control-allow-methods", join_methods(options.allow_methods));
	const std::optional<std::string> requested = request.combined("access-control-request-headers");
	if (!requested || requested->empty()) return reply;
	std::optional<std::string> allowed = normalize_request_headers(*requested, options.max_request_headers);
	if (!allowed) return reply;
	reply.headers.emplace_back("access-control-allow-headers", std::move(*allowed));
	reply.headers.emplace_back(kVary, options.allow_origin == "*" ? "Access-Control-Request-Headers" : "Origin, Access-Control-Request-Headers");
	return reply;
}

}
