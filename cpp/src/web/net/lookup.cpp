// Domain: web-source
#include "portus/web/net/lookup.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <cstring>
#include <memory>
#include <optional>

#include "portus/socket.hpp"

namespace portus::web::net {

namespace {

//sockaddr を実際の型へ写して読む (別の型のポインタとして読まない)
std::optional<IpAddress> read_address(const addrinfo& entry) {
	IpAddress out;
	if (entry.ai_family == AF_INET) {
		sockaddr_in found{};
		std::memcpy(&found, entry.ai_addr, sizeof found);
		std::memcpy(out.bytes.data(), &found.sin_addr, sizeof found.sin_addr);
		return out;
	}
	if (entry.ai_family == AF_INET6) {
		sockaddr_in6 found{};
		std::memcpy(&found, entry.ai_addr, sizeof found);
		out.family = IpAddress::Family::v6;
		std::memcpy(out.bytes.data(), &found.sin6_addr, sizeof found.sin6_addr);
		return out;
	}
	return std::nullopt;
}

const char* failure_name(int code) {
	return code == EAI_AGAIN ? "EAI_AGAIN" : "ENOTFOUND";
}

}

std::vector<IpAddress> system_lookup(const std::string& host) {
	portus::net_init();
	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo* list = nullptr;
	const int code = getaddrinfo(host.c_str(), nullptr, &hints, &list);
	if (code != 0) throw LookupError(std::string("getaddrinfo ") + failure_name(code) + " " + host);
	const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> owned(list, freeaddrinfo);
	std::vector<IpAddress> out;
	for (const addrinfo* entry = list; entry; entry = entry->ai_next) {
		const std::optional<IpAddress> address = read_address(*entry);
		if (address && std::ranges::find(out, *address) == out.end()) out.push_back(*address);
	}
	return out;
}

}
