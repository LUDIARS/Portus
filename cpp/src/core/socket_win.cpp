// Domain: foundation-runtime
//ソケットの処理のうち Winsock の側 (POSIX は socket_posix.cpp)
#include <stdexcept>

#include "portus/socket.hpp"
#include "socket_os.hpp"

namespace portus {

namespace {

//Winsock の長さは int なので、大きな len をそのまま渡すと桁あふれする
int winsock_len(std::size_t len, std::size_t cap) {
	return static_cast<int>(len < cap ? len : cap);
}

//1 回の send に渡す上限。Winsock は送信バッファ (SO_SNDBUF) に少しでも空きがあると、非ブロッキングの send に
//  渡された分を大きさに関係なく丸ごと受け取る (8 MB を渡せば 8 MB がカーネルに入る)。すると TcpConn には
//  送り切ったように見え、読まない相手への送信が詰まっても write_timeout_ms が効かず、遅い相手には
//  keep-alive の期限が送信中から数えられて切られる。区切って渡し、カーネルに溜まる量を SO_SNDBUF + 1 回分に抑える
constexpr std::size_t kWinsockSendChunk = 64 * 1024;

}

namespace detail {

void start_network() {
	WSADATA data;
	if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw std::runtime_error("WSAStartup failed");
}

int last_socket_error() { return WSAGetLastError(); }

bool last_connect_in_progress() {
	const int error = WSAGetLastError();
	return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
}

bool last_wait_interrupted() { return WSAGetLastError() == WSAEINTR; }

void claim_listen_address(native_t fd) {
	//Windows の SO_REUSEADDR は他プロセスによるポートの横取りを許すので、排他で取る
	const int on = 1;
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock の setsockopt は値を const char* で受ける (§C2.5)
	setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
}

}

void close_socket(socket_t fd) {
	if (fd == kInvalidSocket) return;
	closesocket(static_cast<native_t>(fd));
}

void set_nonblocking(socket_t fd) {
	u_long on = 1;
	ioctlsocket(static_cast<native_t>(fd), FIONBIO, &on);
}

void set_nodelay(socket_t fd) {
	const int on = 1;
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock の setsockopt は値を const char* で受ける (§C2.5)
	setsockopt(static_cast<native_t>(fd), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof(on));
}

void shutdown_write(socket_t fd) { shutdown(static_cast<native_t>(fd), SD_SEND); }

bool last_error_would_block() { return WSAGetLastError() == WSAEWOULDBLOCK; }

long socket_recv(socket_t fd, char* buf, std::size_t len) {
	return static_cast<long>(::recv(static_cast<native_t>(fd), buf, winsock_len(len, 0x7fffffff), 0));
}

long socket_send(socket_t fd, const char* buf, std::size_t len) {
	return static_cast<long>(::send(static_cast<native_t>(fd), buf, winsock_len(len, kWinsockSendChunk), 0));
}

void make_wake_pair(socket_t out[2]) {
	net_init();
	//Windows には socketpair が無いので、ループバックの TCP 接続で作る
	Listener l = listen_tcp("127.0.0.1", 0, 1);
	out[1] = connect_tcp("127.0.0.1", l.port, 5000);
	wait_socket(l.fd, kRead, 5000);
	out[0] = accept_tcp(l.fd, nullptr);
	close_socket(l.fd);
	if (out[0] == kInvalidSocket) throw std::runtime_error("cannot create wake pair");
	set_nonblocking(out[1]);
}

}
