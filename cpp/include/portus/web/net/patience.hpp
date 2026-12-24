// Domain: web-source
#pragma once
//通信をいつまで待つか
#include <atomic>
#include <chrono>
#include <memory>

namespace portus::web::net {

using CancelFlag = std::shared_ptr<const std::atomic<bool>>;

class Patience {
public:
	Patience(std::chrono::milliseconds limit, CancelFlag cancel) : deadline_(std::chrono::steady_clock::now() + limit), cancel_(std::move(cancel)) {}

	//次に待ってよい長さ。もう待てない (時間切れか、停止) なら FetchAborted
	[[nodiscard]] int next_wait_ms() const;

private:
	std::chrono::steady_clock::time_point deadline_;
	CancelFlag cancel_;		//null なら時間だけで決める
};

}
