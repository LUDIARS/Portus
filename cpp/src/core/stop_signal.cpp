// Domain: foundation-runtime
#include "portus/stop_signal.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>

#include "platform.hpp"
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>

#include <cerrno>
#include <cstring>
#include <thread>
#endif

namespace portus {

namespace detail {

struct StopSignalState : std::enable_shared_from_this<StopSignalState> {
	EventLoop& loop;
	StopSignal::Callback on_stop;
	int hold_ms;
	std::atomic<bool> fired{false};
	std::atomic<bool> active{true};	//破棄した後に、積まれていた on_stop を呼ばない
	bool released = false;	//Windows の制御ハンドラを待たせる印。registry().mu の中で読み書きする
#ifndef _WIN32
	socket_t wake[2] = { kInvalidSocket, kInvalidSocket };	//[0] をループで読み、[1] へシグナルハンドラが書く
	struct sigaction old_int;
	struct sigaction old_term;
#endif

	StopSignalState(EventLoop& loop_, StopSignal::Callback on_stop_, int hold_ms_) : loop(loop_), on_stop(std::move(on_stop_)), hold_ms(hold_ms_) {}

	//最初の 1 回だけ on_stop をループへ渡す。渡したら true
	bool fire(StopReason reason) {
		if (fired.exchange(true)) return false;
		std::shared_ptr<StopSignalState> self = shared_from_this();
		loop.post([self, reason] {
			if (self->active.load() && self->on_stop) self->on_stop(reason);
		});
		return true;
	}
};

}

namespace {

//OS のハンドラは 1 つの関数なので、今の StopSignal をプロセスに 1 つだけ覚える
struct Registry {
	std::mutex mu;
	std::condition_variable released;
	std::weak_ptr<detail::StopSignalState> active;
	bool installed = false;
};

Registry& registry() {
	static Registry r;
	return r;
}

void unregister(const std::shared_ptr<detail::StopSignalState>& state) {
	Registry& reg = registry();
	{
		std::lock_guard<std::mutex> lock(reg.mu);
		reg.active.reset();
		reg.installed = false;
		state->released = true;
		state->active.store(false);
	}
	reg.released.notify_all();
}

#ifdef _WIN32

//コンソール制御はシステムが作るスレッドで呼ばれる (シグナル文脈ではない) ので、そのままループへ渡せる
BOOL WINAPI on_console_control(DWORD type) {
	StopReason reason = StopReason::Interrupt;
	bool ends_process = false;	//戻るとプロセスが終わる合図
	switch (type) {
	case CTRL_C_EVENT: reason = StopReason::Interrupt; break;
	case CTRL_BREAK_EVENT: reason = StopReason::Break; break;
	case CTRL_CLOSE_EVENT: reason = StopReason::Close; ends_process = true; break;
	case CTRL_LOGOFF_EVENT: reason = StopReason::Logoff; ends_process = true; break;
	case CTRL_SHUTDOWN_EVENT: reason = StopReason::Shutdown; ends_process = true; break;
	default: return FALSE;
	}
	Registry& reg = registry();
	std::unique_lock<std::mutex> lock(reg.mu);
	std::shared_ptr<detail::StopSignalState> state = reg.active.lock();
	if (!state) return FALSE;
	const bool first = state->fire(reason);
	//2 回目の Ctrl+C / Ctrl+Break は既定の処理 (プロセスの終了) に回す (Node の process.once と同じ)
	if (!ends_process) return first ? TRUE : FALSE;
	//停止の手順が終わって StopSignal が破棄されるまで戻らない (戻った時点で OS がプロセスを終わらせる)
	reg.released.wait_for(lock, std::chrono::milliseconds(state->hold_ms > 0 ? state->hold_ms : 0), [&] { return state->released; });
	return TRUE;
}

void install(const std::shared_ptr<detail::StopSignalState>&) {
	if (!SetConsoleCtrlHandler(on_console_control, TRUE)) throw std::runtime_error("SetConsoleCtrlHandler failed");
}

void uninstall(const std::shared_ptr<detail::StopSignalState>&) {
	SetConsoleCtrlHandler(on_console_control, FALSE);
}

#else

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

void install(const std::shared_ptr<detail::StopSignalState>& state) {
	make_wake_pair(state->wake);
	std::weak_ptr<detail::StopSignalState> weak = state;
	const socket_t read_fd = state->wake[0];
	state->loop.dispatch_sync([state, weak, read_fd] {
		state->loop.add(read_fd, kRead, [weak, read_fd](unsigned) {
			unsigned char buf[16];
			for (;;) {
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

void uninstall(const std::shared_ptr<detail::StopSignalState>& state) {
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

#endif

}

const char* stop_reason_name(StopReason reason) {
	switch (reason) {
	case StopReason::Interrupt: return "interrupt";
	case StopReason::Terminate: return "terminate";
	case StopReason::Break: return "break";
	case StopReason::Close: return "close";
	case StopReason::Logoff: return "logoff";
	case StopReason::Shutdown: return "shutdown";
	case StopReason::Requested: return "requested";
	}
	return "unknown";
}

StopSignal::StopSignal(EventLoop& loop, Callback on_stop, int hold_ms)
	: state_(std::make_shared<detail::StopSignalState>(loop, std::move(on_stop), hold_ms)) {
	Registry& reg = registry();
	{
		std::lock_guard<std::mutex> lock(reg.mu);
		if (reg.installed) throw std::logic_error("StopSignal is already installed");
		reg.installed = true;
		reg.active = state_;
	}
	try {
		install(state_);
	} catch (...) {
		unregister(state_);
		throw;
	}
}

StopSignal::~StopSignal() {
	//待たせている Windows の制御ハンドラを先に放す (ハンドラの実行中に登録を外すのを避ける)
	unregister(state_);
	uninstall(state_);
	//ループで実行中の on_stop が終わるまで戻らない (on_stop が掴んだ値を、呼び出し側が破棄の後に壊せるように)
	//  ループの後ろに空の処理を積んで待つ。これより後に回ってくる on_stop は active を見て呼ばない
	//  ループのスレッド (on_stop の中を含む) からはその場で戻り、止まったループではその場で実行する
	state_->loop.dispatch_sync([] {});
}

void StopSignal::request_stop(StopReason reason) {
	state_->fire(reason);
}

bool StopSignal::stop_requested() const {
	return state_->fired.load();
}

}
