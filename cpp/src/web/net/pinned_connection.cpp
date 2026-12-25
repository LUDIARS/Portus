// Domain: web-source
#include "portus/web/net/pinned_connection.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <climits>
#include <cstring>
#include <utility>

#include <openssl/err.h>
#include <openssl/ssl.h>

#include "portus/web/net/fetch_error.hpp"
#include "web/net/connect_failure.hpp"
#include "web/net/tls_context.hpp"

namespace portus::web::net {

namespace {

template <class SocketAddress>
portus::SockAddr packed(const SocketAddress& address, int family) {
	portus::SockAddr out;
	static_assert(sizeof address <= sizeof out.data);
	std::memcpy(out.data, &address, sizeof address);
	out.len = static_cast<int>(sizeof address);
	out.family = family;
	return out;
}

portus::SockAddr socket_address(const IpAddress& address, int port) {
	const auto network_port = htons(static_cast<std::uint16_t>(port));
	if (address.family == IpAddress::Family::v4) {
		sockaddr_in out{};
		out.sin_family = AF_INET;
		out.sin_port = network_port;
		std::memcpy(&out.sin_addr, address.bytes.data(), sizeof out.sin_addr);
		return packed(out, AF_INET);
	}
	sockaddr_in6 out{};
	out.sin6_family = AF_INET6;
	out.sin6_port = network_port;
	std::memcpy(&out.sin6_addr, address.bytes.data(), sizeof out.sin6_addr);
	return packed(out, AF_INET6);
}

FetchError connect_error(int code, const IpAddress& address, int port) {
	return FetchError(std::string("connect ") + connect_failure_name(code) + " " + ip_address_text(address) + ":" + std::to_string(port));
}

std::string tls_failure(const char* what) {
	const unsigned long code = ERR_get_error();
	ERR_clear_error();
	const char* reason = code ? ERR_reason_error_string(code) : nullptr;
	return std::string("tls: ") + what + (reason ? std::string(": ") + reason : "");
}

int clamp_to_int(std::size_t size) {
	return static_cast<int>(std::min<std::size_t>(size, INT_MAX));
}

}

portus::socket_t connect_to(const IpAddress& address, int port, const Patience& patience) {
	portus::net_init();
	bool in_progress = false;
	const portus::socket_t socket = portus::start_connect(socket_address(address, port), &in_progress);
	if (socket == portus::kInvalidSocket) throw connect_error(last_connect_error(), address, port);
	try {
		while (in_progress && portus::wait_socket(socket, portus::kWrite, patience.next_wait_ms()) == 0) {}
		if (const int code = portus::socket_error(socket); code != 0) throw connect_error(code, address, port);
	} catch (...) {
		portus::close_socket(socket);
		throw;
	}
	portus::set_nodelay(socket);
	return socket;
}

void PinnedConnection::SslDeleter::operator()(ssl_st* ssl) const {
	SSL_free(ssl);
}

PinnedConnection::PinnedConnection(portus::socket_t socket, Patience patience) : socket_(socket), patience_(std::move(patience)) {}

PinnedConnection::~PinnedConnection() {
	if (ssl_) SSL_shutdown(ssl_.get());		//終わりを知らせるだけ。返事は待たない
	ERR_clear_error();
	ssl_.reset();
	portus::close_socket(socket_);
}

void PinnedConnection::wait_for(unsigned interest) const {
	while (portus::wait_socket(socket_, interest, patience_.next_wait_ms()) == 0) {}
}

void PinnedConnection::wait_or_fail(int result, const char* what) const {
	switch (SSL_get_error(ssl_.get(), result)) {
	case SSL_ERROR_WANT_READ: return wait_for(portus::kRead);
	case SSL_ERROR_WANT_WRITE: return wait_for(portus::kWrite);
	default: throw FetchError(tls_failure(what));
	}
}

void PinnedConnection::start_tls(const std::string& host) {
	std::unique_ptr<ssl_st, SslDeleter> ssl(SSL_new(client_tls_context()));
	//OpenSSL はソケットを int で受ける。Windows の SOCKET も、値は 32 ビットに収まると決まっている
	if (!ssl || SSL_set_fd(ssl.get(), static_cast<int>(socket_)) != 1 || !expect_certificate_for(ssl.get(), host)) {
		throw FetchError(tls_failure("cannot prepare the session"));
	}
	while (true) {
		ERR_clear_error();
		const int result = SSL_connect(ssl.get());
		if (result == 1) break;
		const int error = SSL_get_error(ssl.get(), result);
		if (error == SSL_ERROR_WANT_READ) wait_for(portus::kRead);
		else if (error == SSL_ERROR_WANT_WRITE) wait_for(portus::kWrite);
		else if (const long verified = SSL_get_verify_result(ssl.get()); verified != X509_V_OK) throw FetchError(X509_verify_cert_error_string(verified));
		else throw FetchError(tls_failure("handshake failed"));
	}
	ssl_ = std::move(ssl);
}

void PinnedConnection::write(std::string_view data) {
	while (!data.empty()) {
		if (ssl_) {
			ERR_clear_error();
			const int written = SSL_write(ssl_.get(), data.data(), clamp_to_int(data.size()));
			if (written > 0) data.remove_prefix(static_cast<std::size_t>(written));
			else wait_or_fail(written, "write failed");
			continue;
		}
		const long written = portus::socket_send(socket_, data.data(), data.size());
		if (written > 0) data.remove_prefix(static_cast<std::size_t>(written));
		else if (portus::last_error_would_block()) wait_for(portus::kWrite);
		else throw FetchError("socket hang up");
	}
}

std::size_t PinnedConnection::read(char* buffer, std::size_t size) {
	while (true) {
		(void)patience_.next_wait_ms();		//相手が途切れずに送り続けていても、時間切れと停止を見る
		if (ssl_) {
			ERR_clear_error();
			const int received = SSL_read(ssl_.get(), buffer, clamp_to_int(size));
			if (received > 0) return static_cast<std::size_t>(received);
			if (SSL_get_error(ssl_.get(), received) == SSL_ERROR_ZERO_RETURN) return 0;
			wait_or_fail(received, "read failed");
			continue;
		}
		const long received = portus::socket_recv(socket_, buffer, size);
		if (received >= 0) return static_cast<std::size_t>(received);
		if (!portus::last_error_would_block()) throw FetchError("socket hang up");
		wait_for(portus::kRead);
	}
}

}
