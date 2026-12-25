// Domain: web-source
#include "portus/web/net/patience.hpp"

#include <algorithm>

#include "portus/web/net/fetch_error.hpp"

namespace portus::web::net {

namespace {

constexpr int kCancelCheckMs = 100;		//停止の印を見る間隔

}

int Patience::next_wait_ms() const {
	if (cancel_ && cancel_->load()) throw FetchAborted();
	const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline_ - std::chrono::steady_clock::now()).count();
	if (left <= 0) throw FetchAborted();
	return static_cast<int>(std::min<long long>(left, kCancelCheckMs));
}

}
