// Domain: foundation-runtime
#pragma once
//停止の合図 (POSIX の SIGINT / SIGTERM、Windows のコンソール制御) をイベントループへ渡す
#include <functional>
#include <memory>

#include "portus/event_loop.hpp"

namespace portus {

enum class StopReason {
	Interrupt,	//SIGINT / CTRL_C_EVENT
	Terminate,	//SIGTERM
	Break,		//CTRL_BREAK_EVENT
	Close,		//CTRL_CLOSE_EVENT (コンソールを閉じた)
	Logoff,		//CTRL_LOGOFF_EVENT
	Shutdown,	//CTRL_SHUTDOWN_EVENT
	Requested,	//request_stop
};

const char* stop_reason_name(StopReason reason);	//"interrupt" / "terminate" / ... (ログ用)

namespace detail {
struct StopSignalState;
}

//停止の合図を 1 回だけ on_stop へ渡す。on_stop はイベントループのスレッドで呼ぶ (停止の手順はそこから始める)
//  同じ合図の 2 回目は OS の既定の動作に戻す (POSIX は SA_RESETHAND、Windows の Ctrl+C / Ctrl+Break は既定の終了処理)
//  プロセスに 1 つだけ作れる (2 つ目は std::logic_error)。EventLoop より先に破棄する。破棄すると元のハンドラに戻す
//  ループのスレッド以外から破棄すると、ループで実行中の on_stop が終わるのを待ってから戻る (まだ呼んでいない on_stop は呼ばない)
//  Windows: 閉じる・ログオフ・シャットダウンは制御ハンドラが戻るとプロセスが終わるので、この StopSignal を破棄するまで
//  (最長 hold_ms) 制御ハンドラを戻さずに待つ。停止の手順を終えてから破棄すること
class StopSignal {
public:
	using Callback = std::function<void(StopReason reason)>;

	StopSignal(EventLoop& loop, Callback on_stop, int hold_ms = 5000);
	~StopSignal();
	StopSignal(const StopSignal&) = delete;
	StopSignal& operator=(const StopSignal&) = delete;

	//プログラムから停止を合図する (管理用の操作や試験)。どのスレッドからでも呼べる
	void request_stop(StopReason reason = StopReason::Requested);
	bool stop_requested() const;

private:
	std::shared_ptr<detail::StopSignalState> state_;
};

}
