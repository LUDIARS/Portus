// Domain: web-source
#include "portus/web/net/public_hop.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "portus/util.hpp"

#include "portus/web/net/fetch_error.hpp"

namespace portus::web::net {

namespace {

constexpr int kNoContent = 204;
constexpr int kResetContent = 205;

//接続の都合で、こちらが決める見出し
bool is_own_header(std::string_view lower_name) {
	return lower_name == "host" || lower_name == "connection" || lower_name == "accept-encoding" || lower_name == "content-length" || lower_name == "transfer-encoding";
}

std::string request_head(const std::string& method, const WebUrl& url, const portus::HeaderList& headers) {
	std::string out = method + " " + url.pathname + url.search + " HTTP/1.1\r\n";
	for (const auto& [name, value] : headers) {
		if (is_own_header(portus::to_lower(name))) continue;
		if (!portus::is_valid_header_name(name) || !portus::is_valid_header_value(value)) throw FetchError("invalid request header: " + name);
		out += name + ": " + value + "\r\n";
	}
	return out + "Accept-Encoding: identity\r\nHost: " + url.host() + "\r\nConnection: close\r\n";
}

bool is_compressed(const portus::Headers& headers) {
	const std::string* encoding = headers.find("content-encoding");
	return encoding && !encoding->empty() && *encoding != "identity";
}

}

IpAddress resolve_public_address(const WebUrl& url, const HostLookup& lookup) {
	if (!is_http(url) || !url.username.empty() || !url.password.empty()) throw BlockedUrlError("only credential-free HTTP(S) URLs are allowed");
	const std::string host = url.bare_hostname();
	const std::optional<IpAddress> literal = parse_ip_address(host);
	const std::vector<IpAddress> addresses = literal ? std::vector{ *literal } : lookup(host);
	if (addresses.empty() || !std::ranges::all_of(addresses, is_public_address)) throw BlockedUrlError("URL resolves to a non-public address");
	return addresses.front();
}

namespace {

std::unique_ptr<PinnedConnection> connect_public(const WebUrl& url, const Patience& patience, const PublicNetwork& network) {
	const IpAddress address = resolve_public_address(url, network.lookup);
	auto connection = std::make_unique<PinnedConnection>(network.connect(address, url.effective_port(), patience), patience);
	if (url.protocol == "https:") connection->start_tls(url.bare_hostname());
	return connection;
}

}

HopResponse fetch_public_hop(const WebUrl& url, const portus::HeaderList& headers, const BodyLimit& limit, const Patience& patience, const PublicNetwork& network,
	const BodyFilter& wants_body) {
	const std::string request = request_head("GET", url, headers) + "\r\n";
	const std::unique_ptr<PinnedConnection> opened = connect_public(url, patience, network);
	PinnedConnection& connection = *opened;
	connection.write(request);

	ResponseReader reader([&](char* buffer, std::size_t size) { return connection.read(buffer, size); });
	portus::ResponseHead head = reader.read_head();
	if (is_compressed(head.headers)) throw FetchError("compressed response to identity request is not supported");
	HopResponse response;
	response.status = head.status;
	const bool has_body = head.status >= 200 && head.status < 300 && head.status != kNoContent && head.status != kResetContent;
	if (has_body && (!wants_body || wants_body(head.headers))) response.body = reader.read_body(head, limit);
	response.headers = std::move(head.headers);
	return response;
}

int post_public_hop(const WebUrl& url, const portus::HeaderList& headers, std::string_view body, const Patience& patience, const PublicNetwork& network) {
	const std::string head = request_head("POST", url, headers) + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
	const std::unique_ptr<PinnedConnection> connection = connect_public(url, patience, network);
	connection->write(head);
	connection->write(body);
	ResponseReader reader([&](char* buffer, std::size_t size) { return connection->read(buffer, size); });
	return reader.read_head().status;
}

}
