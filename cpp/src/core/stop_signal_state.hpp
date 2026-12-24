// Domain: foundation-runtime
#pragma once
//StopSignal の中身と、OS のハンドラの側 (stop_signal_win.cpp / stop_signal_posix.cpp) との境目 (src 内部専用)
#include "portus/stop_signal.hpp"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

#ifndef _WIN32
#include <signal.h>
#endif

namespace portus::detail {

//Thread-safety: thread-compatible (fired と active は atomic、released は StopSignalRegistry::mu の中、残りは StopSignal の生成と破棄だけが触る)
struct StopSignalState : std::enable_shared_from_this<StopSignalState> {
	EventLoop& loop;
	StopSignal::Callback on_stop;
	int hold_ms;
	std::atomic<bool> fired{false};
	std::atomic<bool> active{true};	//破棄した後に、積まれていた on_stop を呼ばない
	bool released = false;	//Windows の制御ハンドラを待たせる印。stop_signal_registry().mu の中で読み書きする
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

//OS のハンドラは 1 つの関数なので、今の StopSignal をプロセスに 1 つだけ覚える
//Thread-safety: thread-safe (mu の中で読み書きする)
struct StopSignalRegistry {
	std::mutex mu;
	std::condition_variable released;
	std::weak_ptr<StopSignalState> active;
	bool installed = false;
};

StopSignalRegistry& stop_signal_registry();

//OS のハンドラを付け外しする。install は失敗を例外で返す
void install_stop_handler(const std::shared_ptr<StopSignalState>& state);
void uninstall_stop_handler(const std::shared_ptr<StopSignalState>& state);

}
