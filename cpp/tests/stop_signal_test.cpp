// Domain: foundation-runtime
//StopSignal: 停止の合図を 1 回だけイベントループへ渡す
#include <csignal>
#include <string>
#ifndef _WIN32
#include <signal.h>
#endif

#include "portus/stop_signal.hpp"
#include "test.hpp"

using namespace portus;

TEST(stop_signal_request, "停止の合図: request_stop は 1 回だけループスレッドで on_stop を呼び、プロセスに 1 つだけ作れる") {
	LoopThread lt;
	std::atomic<int> calls{0};
	std::atomic<bool> on_loop{false};
	std::atomic<int> reason{-1};
	{
		StopSignal stop(lt.loop(), [&](StopReason r) {
			on_loop = lt.loop().in_loop_thread();
			reason = static_cast<int>(r);
			++calls;
		});
		CHECK(!stop.stop_requested());
		stop.request_stop();
		stop.request_stop(StopReason::Terminate);	//2 回目は渡さない
		CHECK(testing::wait_until([&] { return calls.load() == 1; }));
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		CHECK_EQ(calls.load(), 1);
		CHECK(on_loop.load());
		CHECK_EQ(reason.load(), static_cast<int>(StopReason::Requested));
		CHECK(stop.stop_requested());
		CHECK_THROWS(StopSignal(lt.loop(), [](StopReason) {}));
	}
	//破棄した後はまた作れる
	StopSignal again(lt.loop(), [](StopReason) {});
	CHECK(!again.stop_requested());
	CHECK_EQ(std::string(stop_reason_name(StopReason::Terminate)), "terminate");
	CHECK_EQ(std::string(stop_reason_name(StopReason::Close)), "close");
}

TEST(stop_signal_destroyed_before_loop_runs, "停止の合図: 破棄した後に積まれていた on_stop は呼ばない") {
	EventLoop loop;	//まだ回していない。request_stop の知らせは積まれたまま
	std::atomic<int> calls{0};
	{
		StopSignal stop(loop, [&](StopReason) { ++calls; });
		stop.request_stop();
	}
	loop.post([&loop] { loop.stop(); });
	loop.run();
	CHECK_EQ(calls.load(), 0);
}

TEST(stop_signal_waits_running_callback, "停止の合図: ループのスレッド以外から破棄すると、実行中の on_stop が終わるまで戻らない") {
	LoopThread lt;
	std::atomic<bool> started{false};
	std::atomic<bool> finished{false};
	{
		StopSignal stop(lt.loop(), [&](StopReason) {
			started = true;
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			finished = true;
		});
		stop.request_stop();
		CHECK(testing::wait_until([&] { return started.load(); }));
	}
	//on_stop が掴んだ値 (finished など) を、破棄の直後に壊しても安全
	CHECK(finished.load());
}

#ifndef _WIN32
TEST(stop_signal_posix, "停止の合図: SIGTERM をループへ渡し、破棄すると元のハンドラに戻す") {
	struct sigaction before;
	sigaction(SIGTERM, nullptr, &before);
	LoopThread lt;
	std::atomic<int> reason{-1};
	{
		StopSignal stop(lt.loop(), [&](StopReason r) { reason = static_cast<int>(r); });
		std::raise(SIGTERM);	//ハンドラを入れた後に 1 回だけ (2 回目は既定の動作で終了する)
		CHECK(testing::wait_until([&] { return reason.load() == static_cast<int>(StopReason::Terminate); }));
	}
	struct sigaction after;
	sigaction(SIGTERM, nullptr, &after);
	CHECK(after.sa_handler == before.sa_handler);
}
#endif
