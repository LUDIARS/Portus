// Domain: foundation-runtime
#include "portus/socket.hpp"

#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>

#include "platform.hpp"
#include "socket_os.hpp"
#include "socket_wait.hpp"

namespace portus {

void net_init() {
	static std::once_flag once;
	std::call_once(once, detail::start_network);
}

int socket_error(socket_t fd) {
	int err = 0;
	socklen_t len = sizeof(err);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock の getsockopt は値を char* で受ける (§C2.5)
	if (getsockopt(static_cast<native_t>(fd), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) != 0) return detail::last_socket_error();
	return err;
}

std::vector<SockAddr> resolve_tcp(const std::string& host, int port) {
	net_init();
	struct addrinfo hints;
	std::memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;

	struct addrinfo* list = nullptr;
	const std::string service = std::to_string(port);
	if (getaddrinfo(host.c_str(), service.c_str(), &hints, &list) != 0 || !list) {
		throw std::runtime_error("cannot resolve " + host);
	}

	std::vector<SockAddr> out;
	for (struct addrinfo* p = list; p; p = p->ai_next) {
		SockAddr a;
		if (static_cast<std::size_t>(p->ai_addrlen) > sizeof(a.data)) continue;
		std::memcpy(a.data, p->ai_addr, p->ai_addrlen);
		a.len = static_cast<int>(p->ai_addrlen);
		a.family = p->ai_family;
		out.push_back(a);
	}
	freeaddrinfo(list);
	if (out.empty()) throw std::runtime_error("cannot resolve " + host);
	return out;
}

static int bound_port(native_t fd) {
	struct sockaddr_storage ss;
	socklen_t len = sizeof(ss);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&ss), &len) != 0) return 0;
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	if (ss.ss_family == AF_INET) return ntohs(reinterpret_cast<struct sockaddr_in*>(&ss)->sin_port);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	if (ss.ss_family == AF_INET6) return ntohs(reinterpret_cast<struct sockaddr_in6*>(&ss)->sin6_port);
	return 0;
}

Listener listen_tcp(const std::string& host, int port, int backlog) {
	const std::vector<SockAddr> addrs = resolve_tcp(host, port);
	const SockAddr& addr = addrs.front();

	native_t fd = ::socket(addr.family, SOCK_STREAM, 0);
	if (static_cast<socket_t>(fd) == kInvalidSocket) throw std::runtime_error("socket() failed");

	detail::claim_listen_address(fd);
	//"::" で IPv4 も受ける (デュアルスタック)。既定は OS で違う (Linux は多くが 0、Windows は 1) ので明示する
	//  特定の IPv6 アドレス ("::1" など) では、そのアドレス以外を受けることはない
	if (addr.family == AF_INET6) {
		int v6only = 0;
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock の setsockopt は値を char* で受ける (§C2.5)
		setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only));
	}

	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	if (::bind(fd, reinterpret_cast<const struct sockaddr*>(addr.data), addr.len) != 0 || ::listen(fd, backlog) != 0) {
		close_socket(static_cast<socket_t>(fd));
		throw std::runtime_error("cannot listen on " + host + ":" + std::to_string(port));
	}
	set_nonblocking(static_cast<socket_t>(fd));

	Listener l;
	l.fd = static_cast<socket_t>(fd);
	l.port = bound_port(fd);
	return l;
}

static std::string numeric_address(const struct sockaddr_storage& ss, socklen_t len) {
	char host[64] = "";
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	getnameinfo(reinterpret_cast<const struct sockaddr*>(&ss), len, host, sizeof(host), nullptr, 0, NI_NUMERICHOST);
	return host;
}

std::string local_address(socket_t fd) {
	struct sockaddr_storage ss;
	socklen_t len = sizeof(ss);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	if (getsockname(static_cast<native_t>(fd), reinterpret_cast<struct sockaddr*>(&ss), &len) != 0) return "";
	return numeric_address(ss, len);
}

socket_t accept_tcp(socket_t listener, std::string* peer) {
	struct sockaddr_storage ss;
	socklen_t len = sizeof(ss);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	native_t fd = ::accept(static_cast<native_t>(listener), reinterpret_cast<struct sockaddr*>(&ss), &len);
	if (static_cast<socket_t>(fd) == kInvalidSocket) return kInvalidSocket;

	if (peer) *peer = numeric_address(ss, len);
	set_nonblocking(static_cast<socket_t>(fd));
	set_nodelay(static_cast<socket_t>(fd));
	return static_cast<socket_t>(fd);
}

socket_t start_connect(const SockAddr& addr, bool* in_progress) {
	net_init();
	*in_progress = false;
	native_t fd = ::socket(addr.family, SOCK_STREAM, 0);
	if (static_cast<socket_t>(fd) == kInvalidSocket) return kInvalidSocket;
	set_nonblocking(static_cast<socket_t>(fd));
	set_nodelay(static_cast<socket_t>(fd));

	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): ソケット API はアドレスを sockaddr* で受け渡す (§C2.5)
	if (::connect(fd, reinterpret_cast<const struct sockaddr*>(addr.data), addr.len) == 0) return static_cast<socket_t>(fd);
	if (detail::last_connect_in_progress()) {
		*in_progress = true;
		return static_cast<socket_t>(fd);
	}
	close_socket(static_cast<socket_t>(fd));
	return kInvalidSocket;
}

SocketWaitResult wait_socket_status(socket_t fd, unsigned interest, int timeout_ms) {
	pollfd_t p;
	std::memset(&p, 0, sizeof(p));
	p.fd = static_cast<native_t>(fd);
	if (interest & kRead) p.events |= POLLIN;
	if (interest & kWrite) p.events |= POLLOUT;

	SocketWaitResult result;
	const int n = poll_sockets(&p, 1, timeout_ms);
	if (n < 0) {
		result.status = detail::last_wait_interrupted() ? SocketWaitStatus::Idle : SocketWaitStatus::Failed;
		return result;
	}
	if (n == 0) return result;

	unsigned out = 0;
	if (p.revents & POLLIN) out |= kRead;
	if (p.revents & POLLOUT) out |= kWrite;
	if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) out |= kError | kRead;
	result.events = out;
	if (out != 0) result.status = SocketWaitStatus::Ready;
	return result;
}

unsigned wait_socket(socket_t fd, unsigned interest, int timeout_ms) {
	return wait_socket_status(fd, interest, timeout_ms).events;	//期限切れも poll の失敗も 0 (従来どおり)
}

socket_t connect_tcp(const std::string& host, int port, int timeout_ms) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	for (const SockAddr& addr : resolve_tcp(host, port)) {
		bool in_progress = false;
		socket_t fd = start_connect(addr, &in_progress);
		if (fd == kInvalidSocket) continue;
		if (!in_progress) return fd;

		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
		if (left > 0 && (wait_socket(fd, kWrite, static_cast<int>(left)) & kWrite) && socket_error(fd) == 0) return fd;
		close_socket(fd);
	}
	throw std::runtime_error("cannot connect to " + host + ":" + std::to_string(port));
}

}
