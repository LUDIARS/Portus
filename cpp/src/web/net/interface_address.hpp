// Domain: web-source
#pragma once
//OS から受け取ったアドレスを文字列にする (interfaces_win.cpp と interfaces_posix.cpp だけが使う)
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <cstring>
#include <optional>
#include <string>

namespace portus::web::net {

//IPv4 と IPv6 でなければ nullopt
[[nodiscard]] inline std::optional<std::string> address_text(const sockaddr* address) {
	if (!address) return std::nullopt;
	char text[INET6_ADDRSTRLEN] = {};
	//sockaddr を実際の型へ写して読む (別の型のポインタとして読まない)
	if (address->sa_family == AF_INET) {
		sockaddr_in v4{};
		std::memcpy(&v4, address, sizeof v4);
		if (!inet_ntop(AF_INET, &v4.sin_addr, text, sizeof text)) return std::nullopt;
	} else if (address->sa_family == AF_INET6) {
		sockaddr_in6 v6{};
		std::memcpy(&v6, address, sizeof v6);
		if (!inet_ntop(AF_INET6, &v6.sin6_addr, text, sizeof text)) return std::nullopt;
	} else {
		return std::nullopt;
	}
	return std::string(text);
}

}
