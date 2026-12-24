// Domain: foundation-runtime
#include "portus/paseto_refresh.hpp"

#include <atomic>
#include <cstdint>
#include <exception>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

#include "portus/event_loop.hpp"
#include "portus/thread_pool.hpp"

namespace portus {

namespace {

constexpr const char* kQueueFull = "worker queue full";
constexpr const char* kUnknownError = "unknown error";

}

//ワーカーに渡した仕事は Impl を共有で持つので、refresher を壊した後に戻ってきた取得も Impl の中だけを触って終われる
struct PasetoKeyRefresher::Impl : std::enable_shared_from_this<Impl> {
	Impl(EventLoop& loop_, ThreadPool& pool_, PasetoKeyRing& ring_, Fetch fetch_, int period_ms_, Report report_)
		: loop(loop_), pool(pool_), ring(ring_), fetch(std::move(fetch_)), report(std::move(report_)), period_ms(period_ms_) {}

	EventLoop& loop;
	ThreadPool& pool;
	PasetoKeyRing& ring;
	const Fetch fetch;
	const Report report;
	const int period_ms;

	//ループスレッドだけが触る
	std::uint64_t timer = 0;
	bool started = false;
	bool closed_on_loop = false;	//stop の後。新しい取得を始めない

	std::atomic<bool> stop_requested{ false };
	std::atomic<bool> in_flight{ false };	//ワーカーに渡してから report を終えるまで

	//鍵集合への追加と report を stop と排他にする。stop が戻った後に ring と report へ触れないための関門
	std::mutex gate;
	bool closed = false;	//gate の中で読み書きする
	std::atomic<std::thread::id> reporting{};	//gate を持って report を呼んでいるスレッド (report の中から呼ばれた stop が自分を待たないように)

	//ループスレッドで呼ぶ。すぐに 1 回取得し、以後は period ごと
	void begin() {
		if (started || closed_on_loop) return;
		started = true;
		tick();
		const std::weak_ptr<Impl> weak = weak_from_this();
		timer = loop.set_timer(period_ms, [weak] {
			if (const auto self = weak.lock()) self->tick();
		}, true);
	}

	//ループスレッドで呼ぶ。前の取得が終わっていなければ、この周期は飛ばす (Node の setInterval と違い重ねない)
	void tick() {
		if (closed_on_loop || in_flight.exchange(true)) return;
		const std::shared_ptr<Impl> self = shared_from_this();
		if (pool.submit([self] { self->run(); })) return;
		//ワーカーに渡せなかった。取得はしていないので鍵集合はそのまま。in_flight を倒した後なのでワーカーの report とは重ならない
		in_flight = false;
		PasetoRefreshReport failed;
		failed.error = kQueueFull;
		failed.total = ring.size();
		deliver(failed);
	}

	//ワーカーで呼ぶ。取得と読み取りはロックの外 (時間がかかる)、追加と報告は gate の中
	void run() {
		struct ClearInFlight {
			std::atomic<bool>& flag;
			~ClearInFlight() { flag = false; }
		} clear{ in_flight };

		PasetoRefreshReport result;
		std::optional<PasetoKeySet> set = fetch_key_set(result.error);
		const std::lock_guard<std::mutex> lock(gate);
		if (closed) return;	//取得中に stop された。結果は捨てる
		if (set) apply(*set, result);
		result.total = ring.size();
		reporting = std::this_thread::get_id();
		deliver(result);
		reporting = std::thread::id();
	}

	std::optional<PasetoKeySet> fetch_key_set(std::string& error) const {
		try {
			return parse_paseto_key_set(fetch());
		} catch (const std::exception& e) {
			error = e.what();
		} catch (...) {
			//ワーカーの外へ出すと std::terminate になるので、型の分からない例外も取得の失敗として報告する
			error = kUnknownError;
		}
		return std::nullopt;
	}

	void apply(PasetoKeySet& set, PasetoRefreshReport& result) {
		try {
			result.merged = ring.merge(set.keys);	//写しを作って差し替えるので、投げたときは前の鍵集合のまま
			result.skipped = std::move(set.skipped);
			result.ok = true;
		} catch (const std::exception& e) {
			result.error = e.what();
		}
	}

	void deliver(const PasetoRefreshReport& result) const {
		if (!report) return;
		try {
			report(result);
		} catch (...) {
			//report はログを書くための口。投げてもワーカー・ループを止めない (外へ出すと std::terminate になる) ので、ここで捨てる
		}
	}
};

PasetoKeyRefresher::PasetoKeyRefresher(EventLoop& loop, ThreadPool& pool, PasetoKeyRing& ring, Fetch fetch,
	std::chrono::milliseconds period, Report report) {
	if (!fetch) throw std::invalid_argument("PasetoKeyRefresher: fetch is required");
	if (period.count() < 1 || period.count() > std::numeric_limits<int>::max()) {
		throw std::invalid_argument("PasetoKeyRefresher: period must be between 1 ms and INT_MAX ms");
	}
	impl_ = std::make_shared<Impl>(loop, pool, ring, std::move(fetch), static_cast<int>(period.count()), std::move(report));
}

PasetoKeyRefresher::~PasetoKeyRefresher() {
	stop();
}

void PasetoKeyRefresher::start() {
	const std::weak_ptr<Impl> weak = impl_;
	impl_->loop.dispatch([weak] {
		if (const auto self = weak.lock()) self->begin();
	});
}

void PasetoKeyRefresher::stop() {
	Impl& s = *impl_;
	if (s.stop_requested.exchange(true)) return;
	s.loop.dispatch_sync([&s] {
		s.closed_on_loop = true;
		if (s.timer != 0) {
			s.loop.cancel_timer(s.timer);
			s.timer = 0;
		}
	});
	//report の中から呼ばれたときは、このスレッドが gate を持っている (待つと自分を待つことになる)
	if (s.reporting.load() == std::this_thread::get_id()) {
		s.closed = true;
		return;
	}
	const std::lock_guard<std::mutex> lock(s.gate);
	s.closed = true;
}

}
