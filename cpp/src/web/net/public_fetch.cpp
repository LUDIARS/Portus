// Domain: web-source
#include "portus/web/net/public_fetch.hpp"

#include <string_view>

#include "portus/web/charset/decode.hpp"
#include "portus/web/net/declared_charset.hpp"
#include "portus/web/net/fetch_error.hpp"

namespace portus::web::net {

namespace {

constexpr int kMaxRedirects = 5;
constexpr const char* kDefaultUserAgent = "Mozilla/5.0 (compatible; PortusFetch/1.0)";
constexpr const char* kDefaultAcceptLanguage = "ja,en;q=0.8";
constexpr const char* kDefaultAccept = "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.5";

WebUrl require_url(std::optional<WebUrl> url) {
	if (!url) throw FetchError("Invalid URL");
	return std::move(*url);
}

portus::HeaderList request_headers(const PublicFetchOptions& options, bool same_origin) {
	portus::HeaderList headers = {
		{ "User-Agent", options.user_agent.value_or(kDefaultUserAgent) },
		{ "Accept", options.accept.value_or(kDefaultAccept) },
		{ "Accept-Language", options.accept_language.value_or(kDefaultAcceptLanguage) },
	};
	if (same_origin) headers.insert(headers.end(), options.extra_headers.begin(), options.extra_headers.end());
	return headers;
}

std::string decode_text(const std::string& bytes, const std::string& content_type) {
	const std::string charset = declared_charset(content_type, bytes);
	std::optional<std::string> text = charset::decode(bytes, charset);
	if (!text) throw FetchError("unsupported charset: " + charset);
	return std::move(*text);
}

}

PublicResponse fetch_public(const std::string& initial_url, const PublicFetchOptions& options, const PublicNetwork& network) {
	const Patience patience(options.timeout, options.cancel);
	WebUrl url = require_url(parse_web_url(initial_url));
	std::string shown_url = initial_url;
	const std::string initial_origin = url.origin();
	BodyLimit limit = options.max_bytes;
	limit.is_cut = options.is_cut;
	for (int hop = 0; hop <= kMaxRedirects; ++hop) {
		HopResponse response = fetch_public_hop(url, request_headers(options, url.origin() == initial_origin), limit, patience, network, options.wants_body);
		if (response.status >= 300 && response.status < 400) {
			const std::string location = response.headers.get("location");
			if (location.empty()) throw FetchError("redirect " + std::to_string(response.status) + " without location");
			url = require_url(resolve_web_url(location, url));
			shown_url = url.href();
			continue;
		}
		return { response.status, std::move(response.headers), std::move(response.body), shown_url };
	}
	throw FetchError("too many redirects (>" + std::to_string(kMaxRedirects) + ")");
}

PublicText fetch_public_text(const std::string& url, const PublicFetchOptions& options, const PublicNetwork& network) {
	const PublicResponse response = fetch_public(url, options, network);
	//状態の文は受け取らないので、番号の後ろは空く (Node 版と同じ文面)
	if (response.status < 200 || response.status >= 300) throw FetchError("HTTP " + std::to_string(response.status) + " ");
	const std::string content_type = response.headers.get("content-type");
	return { decode_text(response.body, content_type), response.final_url, content_type };
}

}
