// Domain: foundation-runtime
//ソケットの処理のうち POSIX の側 (Windows は socket_win.cpp)
#include <csignal>
#include <stdexcept>

#include "portus/socket.hpp"
#include "socket_os.hpp"

namespace portus {

namespace detail {

void start_network() {
	//切れた相手への書き込みはエラーで受け取る (OpenSSL 経由の書き込みは MSG_NOSIGNAL を付けられない)
	std::signal(SIGPIPE, SIG_IGN);
}

int last_socket_error() { return errno; }

bool last_connect_in_progress() { return errno == EINPROGRESS || errno == EINTR; }

bool last_wait_interrupted() { return errno == EINTR; }

void claim_listen_address(native_t fd) {
	const int on = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
}

}

void close_socket(socket_t fd) {
	if (fd == kInvalidSocket) return;
	::close(fd);
}

void set_nonblocking(socket_t fd) {
	int flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
}

void set_nodelay(socket_t fd) {
	const int on = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#if !defined(MSG_NOSIGNAL) && defined(SO_NOSIGPIPE)
	setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
}

void shutdown_write(socket_t fd) { shutdown(fd, SHUT_WR); }

bool last_error_would_block() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

long socket_recv(socket_t fd, char* buf, std::size_t len) {
	return static_cast<long>(::recv(fd, buf, len, 0));
}

long socket_send(socket_t fd, const char* buf, std::size_t len) {
#ifdef MSG_NOSIGNAL
	const int flags = MSG_NOSIGNAL;	//相手が切れていても SIGPIPE で落ちない
#else
	const int flags = 0;
#endif
	return static_cast<long>(::send(fd, buf, len, flags));
}

void make_wake_pair(socket_t out[2]) {
	net_init();
	int fds[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) throw std::runtime_error("socketpair failed");
	out[0] = fds[0];
	out[1] = fds[1];
	set_nonblocking(out[0]);
	set_nonblocking(out[1]);
}

}
