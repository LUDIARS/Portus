// Domain: foundation-runtime
//停止の合図のうち POSIX のシグナルの側 (Windows は stop_signal_win.cpp)
#include <signal.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <thread>

#include "platform.hpp"
#include "stop_signal_state.hpp"

namespace portus::detail {

namespace {

//シグナルハンドラが書き込む先。ハンドラ内で使えるのはロックの無い読み書きと write だけ
std::atomic<int> g_signal_fd{-1};
//実行中のハンドラの数。sigaction は他のスレッドで実行中のハンドラを待たないので、書き込み先を閉じる前にこれが 0 になるのを待つ
std::atomic<int> g_handlers_running{0};
static_assert(std::atomic<int>::is_always_lock_free, "signal handler needs lock-free atomics");

void on_stop_signal(int signal_number) {
	const int saved = errno;
	//数えてから書き込み先を読む (どちらも seq_cst)。uninstall が -1 を書いた後に数えたハンドラは必ず -1 を読む
	g_handlers_running.fetch_add(1);
	const int fd = g_signal_fd.load();
	if (fd >= 0) {
		const unsigned char code = static_cast<unsigned char>(signal_number);
		const ssize_t written = ::write(fd, &code, 1);
		(void)written;	//満杯なら既に合図が届いている
	}
	g_handlers_running.fetch_sub(1);
	errno = saved;
}

}

void install_stop_handler(const std::shared_ptr<StopSignalState>& state) {
	make_wake_pair(state->wake);
	std::weak_ptr<StopSignalState> weak = state;
	const socket_t read_fd = state->wake[0];
	state->loop.dispatch_sync([state, weak, read_fd] {
		state->loop.add(read_fd, kRead, [weak, read_fd](unsigned) {
			unsigned char buf[16];
			for (;;) {
				// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): バイト列を受け取る unsigned char の読み替え (§C2.5)
				const long n = socket_recv(read_fd, reinterpret_cast<char*>(buf), sizeof(buf));
				if (n <= 0) return;
				auto self = weak.lock();
				if (!self) return;
				for (long i = 0; i < n; ++i) self->fire(buf[i] == SIGINT ? StopReason::Interrupt : StopReason::Terminate);
			}
		});
	});
	g_signal_fd.store(static_cast<int>(state->wake[1]));

	struct sigaction action;
	std::memset(&action, 0, sizeof(action));
	action.sa_handler = on_stop_signal;
	sigemptyset(&action.sa_mask);
	//SA_RESETHAND: 同じシグナルの 2 回目は既定の動作 (終了) に戻す (Node の process.once と同じ)
	action.sa_flags = SA_RESETHAND | SA_RESTART;
	sigaction(SIGINT, &action, &state->old_int);
	sigaction(SIGTERM, &action, &state->old_term);
}

void uninstall_stop_handler(const std::shared_ptr<StopSignalState>& state) {
	//ハンドラを戻し、書き込み先を外し、それより前に入って書き込み先を読んだかもしれないハンドラが抜けるのを待ってから閉じる
	//  (待たずに閉じると、閉じた番号が別のファイルに使い回された後でそこへ書きうる)。ハンドラは write 1 回で抜ける
	sigaction(SIGINT, &state->old_int, nullptr);
	sigaction(SIGTERM, &state->old_term, nullptr);
	g_signal_fd.store(-1);
	while (g_handlers_running.load() != 0) std::this_thread::yield();
	const socket_t read_fd = state->wake[0];
	state->loop.dispatch_sync([state, read_fd] { state->loop.remove(read_fd); });
	close_socket(state->wake[0]);
	close_socket(state->wake[1]);
	state->wake[0] = kInvalidSocket;
	state->wake[1] = kInvalidSocket;
}

}
