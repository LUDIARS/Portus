// Domain: external-clients
#include "cancel_wait.hpp"

#include <algorithm>
#include <exception>
#include <vector>

#include "../core/socket_wait.hpp"
#include "portus/net.hpp"

namespace portus {

namespace {

constexpr std::chrono::milliseconds kCancelCheck{kFetchCancelCheckMs};

//期限か取り消しまで fd を待つ。Ready は事象あり、Idle は期限切れ、Failed は poll 自体の失敗
//  待ち直すのは、区切りが尽きたときとシグナルで早く戻ったとき (Idle) だけ。poll の失敗は繰り返しても直らないので、
//  待ち直さずにすぐ返す (期限まで CPU を回し続けない)
SocketWaitResult wait_sliced(socket_t fd, unsigned interest, FetchDeadline deadline, const std::atomic<bool>* cancel) {
	for (;;) {
		throw_if_cancelled(cancel);
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
		if (left.count() <= 0) return SocketWaitResult{};
		//印が無い呼び出しは区切らない (期限まで 1 回で待つ、従来どおりの待ち方)
		const auto slice = cancel ? (std::min)(left, kCancelCheck) : left;
		//slice は timeout_ms (int) から作った期限までの残りなので int に収まる
		const SocketWaitResult result = wait_socket_status(fd, interest, static_cast<int>(slice.count()));
		if (result.status != SocketWaitStatus::Idle) return result;
	}
}

}

void throw_if_cancelled(const std::atomic<bool>* cancel) {
	if (cancel && cancel->load()) throw FetchCancelled();
}

void wait_socket_until(socket_t fd, unsigned interest, FetchDeadline deadline, const std::atomic<bool>* cancel) {
	//期限切れも poll の失敗も、従来の Channel::wait と同じく timeout として知らせる (失敗はその場で、待ち直さない)
	if (wait_sliced(fd, interest, deadline, cancel).status != SocketWaitStatus::Ready) throw FetchError("timeout");
}

socket_t connect_until(const std::string& host, int port, FetchDeadline deadline, const std::atomic<bool>* cancel) {
	std::vector<SockAddr> addrs;
	try {
		addrs = resolve_tcp(host, port);
	} catch (const std::exception& ex) {
		throw FetchError(ex.what());
	}
	for (const SockAddr& addr : addrs) {
		throw_if_cancelled(cancel);	//名前解決の間に立った印は、ここで初めて見える
		bool in_progress = false;
		const socket_t fd = start_connect(addr, &in_progress);
		if (fd == kInvalidSocket) continue;
		if (!in_progress) return fd;

		SocketWaitResult waited;
		try {
			waited = wait_sliced(fd, kWrite, deadline, cancel);
		} catch (...) {
			close_socket(fd);	//取り消しで抜けるときも、作りかけのソケットを残さない
			throw;
		}
		//期限切れ・poll の失敗・接続の失敗は、connect_tcp と同じく次の候補へ進む
		if (waited.status == SocketWaitStatus::Ready && (waited.events & kWrite) && socket_error(fd) == 0) return fd;
		close_socket(fd);
	}
	throw FetchError("cannot connect to " + host + ":" + std::to_string(port));
}

}
