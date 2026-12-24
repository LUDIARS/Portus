// Domain: foundation-runtime
//StopSignal の OS によらない側。ハンドラの付け外しは stop_signal_win.cpp / stop_signal_posix.cpp
#include "portus/stop_signal.hpp"

#include <mutex>
#include <stdexcept>

#include "stop_signal_state.hpp"

namespace portus {

namespace detail {

StopSignalRegistry& stop_signal_registry() {
	static StopSignalRegistry r;
	return r;
}

}

namespace {

void unregister(const std::shared_ptr<detail::StopSignalState>& state) {
	detail::StopSignalRegistry& reg = detail::stop_signal_registry();
	{
		std::lock_guard<std::mutex> lock(reg.mu);
		reg.active.reset();
		reg.installed = false;
		state->released = true;
		state->active.store(false);
	}
	reg.released.notify_all();
}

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
	detail::StopSignalRegistry& reg = detail::stop_signal_registry();
	{
		std::lock_guard<std::mutex> lock(reg.mu);
		if (reg.installed) throw std::logic_error("StopSignal is already installed");
		reg.installed = true;
		reg.active = state_;
	}
	try {
		detail::install_stop_handler(state_);
	} catch (...) {
		unregister(state_);
		throw;
	}
}

StopSignal::~StopSignal() {
	//待たせている Windows の制御ハンドラを先に放す (ハンドラの実行中に登録を外すのを避ける)
	unregister(state_);
	detail::uninstall_stop_handler(state_);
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
