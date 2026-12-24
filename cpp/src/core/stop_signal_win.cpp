// Domain: foundation-runtime
//停止の合図のうち Windows のコンソール制御の側 (POSIX は stop_signal_posix.cpp)
#include <chrono>
#include <stdexcept>

#include "platform.hpp"
#include "stop_signal_state.hpp"

#include <windows.h>

namespace portus::detail {

namespace {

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
	StopSignalRegistry& reg = stop_signal_registry();
	std::unique_lock<std::mutex> lock(reg.mu);
	std::shared_ptr<StopSignalState> state = reg.active.lock();
	if (!state) return FALSE;
	const bool first = state->fire(reason);
	//2 回目の Ctrl+C / Ctrl+Break は既定の処理 (プロセスの終了) に回す (Node の process.once と同じ)
	if (!ends_process) return first ? TRUE : FALSE;
	//停止の手順が終わって StopSignal が破棄されるまで戻らない (戻った時点で OS がプロセスを終わらせる)
	reg.released.wait_for(lock, std::chrono::milliseconds(state->hold_ms > 0 ? state->hold_ms : 0), [&] { return state->released; });
	return TRUE;
}

}

void install_stop_handler(const std::shared_ptr<StopSignalState>&) {
	if (!SetConsoleCtrlHandler(on_console_control, TRUE)) throw std::runtime_error("SetConsoleCtrlHandler failed");
}

void uninstall_stop_handler(const std::shared_ptr<StopSignalState>&) {
	SetConsoleCtrlHandler(on_console_control, FALSE);
}

}
