// Domain: foundation-runtime
#include "portus/crypto.hpp"
#include "portus/event_loop.hpp"
#include "portus/json.hpp"
#include "portus/paseto.hpp"
#include "portus/paseto_refresh.hpp"
#include "portus/thread_pool.hpp"
#include "test.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace portus;

//取得関数は偽物 (ネットワークに繋がない)。鍵の中身は検証に使わないので、kid ごとに違う 32 バイトを入れる

namespace {

constexpr std::chrono::hours kSixHours{ 6 };	//Aedilis の周期 (タイマーが張れることだけを見る)
constexpr std::chrono::milliseconds kShortPeriod{ 10 };

Json key_set_body(std::initializer_list<std::pair<std::string, std::string>> entries) {
	Json keys = Json::array();
	for (const auto& entry : entries) {
		keys.push_back(Json::object({ { "kid", entry.first }, { "public_key", base64_encode(entry.second) } }));
	}
	return Json::object({ { "keys", keys } });
}

std::string key_bytes(char fill) {
	return std::string(32, fill);
}

void sleep_ms(int ms) {
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

//report の写しを溜める (ワーカー・ループのどちらから呼ばれてもよい)
class ReportLog {
public:
	PasetoKeyRefresher::Report sink() {
		return [this](const PasetoRefreshReport& report) {
			std::lock_guard<std::mutex> lock(mu_);
			reports_.push_back(report);
		};
	}
	std::size_t count() {
		std::lock_guard<std::mutex> lock(mu_);
		return reports_.size();
	}
	std::vector<PasetoRefreshReport> all() {
		std::lock_guard<std::mutex> lock(mu_);
		return reports_;
	}

private:
	std::mutex mu_;
	std::vector<PasetoRefreshReport> reports_;
};

//取得関数を止めておく栓。release するまで fetch はワーカーの上で待つ
class Latch {
public:
	void wait() const {
		while (!open_) sleep_ms(1);
	}
	void release() { open_ = true; }

private:
	std::atomic<bool> open_{ false };
};

}

TEST(paseto_refresh_initial, "PASETO 鍵の定期取得: start ですぐに 1 回取得し、鍵を足して結果を報告する") {
	std::atomic<int> calls{ 0 };
	ReportLog log;
	LoopThread lt;
	ThreadPool pool(1);
	PasetoKeyRing ring;
	PasetoKeyRefresher refresher(lt.loop(), pool, ring, [&calls] {
		++calls;
		return key_set_body({ { "v1", key_bytes('\x01') }, { "short", std::string(31, 'x') } });
	}, kSixHours, log.sink());

	sleep_ms(30);
	CHECK_EQ(calls.load(), 0);	//start までは取得しない
	refresher.start();
	CHECK(testing::wait_until([&] { return log.count() == 1; }));
	const std::vector<PasetoRefreshReport> reports = log.all();
	CHECK_EQ(reports.size(), 1u);
	if (reports.size() == 1) {
		const PasetoRefreshReport& r = reports[0];
		CHECK(r.ok && r.error.empty());
		CHECK(r.merged.added == 1 && r.merged.replaced == 0 && r.merged.rejected.empty());
		CHECK_EQ(r.total, 1u);
		CHECK(r.skipped.size() == 1 && r.skipped[0].kid == "short" && r.skipped[0].decoded_length == 31u);
	}
	CHECK_EQ(ring.size(), 1u);

	refresher.start();	//2 回目は何もしない (取得を増やさない)
	sleep_ms(50);
	CHECK_EQ(calls.load(), 1);
	CHECK_EQ(log.count(), 1u);
}

TEST(paseto_refresh_failure_keeps_keys, "PASETO 鍵の定期取得: 取得の失敗・読めない鍵配布は鍵集合を変えずに理由を報告する") {
	ReportLog log;
	LoopThread lt;
	ThreadPool pool(1);
	PasetoKeyRing ring;
	ring.merge({ { "existing", key_bytes('\x02') } });

	{
		PasetoKeyRefresher refresher(lt.loop(), pool, ring, []() -> Json { throw std::runtime_error("fetch failed: 503"); }, kSixHours, log.sink());
		refresher.start();
		CHECK(testing::wait_until([&] { return log.count() == 1; }));
	}
	{
		//要素数が上限を超える鍵配布は一部も採らず、取得の失敗として扱う
		Json many = Json::array();
		for (std::size_t i = 0; i <= kPasetoMaxKeySetEntries; ++i) {
			many.push_back(Json::object({ { "kid", "k" + std::to_string(i) }, { "public_key", base64_encode(key_bytes('\x03')) } }));
		}
		const Json body = Json::object({ { "keys", many } });
		PasetoKeyRefresher refresher(lt.loop(), pool, ring, [body] { return body; }, kSixHours, log.sink());
		refresher.start();
		CHECK(testing::wait_until([&] { return log.count() == 2; }));
	}
	{
		//型の分からない例外も取得の失敗として報告し、ワーカーを止めない
		PasetoKeyRefresher refresher(lt.loop(), pool, ring, []() -> Json { throw 42; }, kSixHours, log.sink());
		refresher.start();
		CHECK(testing::wait_until([&] { return log.count() == 3; }));
	}

	const std::vector<PasetoRefreshReport> reports = log.all();
	CHECK_EQ(reports.size(), 3u);
	if (reports.size() == 3) {
		CHECK(!reports[0].ok && reports[0].error == "fetch failed: 503" && reports[0].total == 1u && reports[0].merged.added == 0u);
		CHECK(!reports[1].ok && !reports[1].error.empty() && reports[1].total == 1u && reports[1].merged.added == 0u);
		CHECK(!reports[2].ok && !reports[2].error.empty() && reports[2].total == 1u);
	}
	CHECK_EQ(ring.size(), 1u);	//既存の鍵は残り、何も足されていない
}

TEST(paseto_refresh_periodic_and_stop, "PASETO 鍵の定期取得: 周期ごとに取得し、stop の後は鍵集合にも報告にも触れない") {
	std::atomic<int> calls{ 0 };
	ReportLog log;
	LoopThread lt;
	ThreadPool pool(2);
	PasetoKeyRing ring;
	//呼ぶたびに新しい kid を返す (stop の後に取得の結果が足されていないことを鍵の数で見る)
	PasetoKeyRefresher refresher(lt.loop(), pool, ring, [&calls] {
		const int n = ++calls;
		return key_set_body({ { "k" + std::to_string(n), key_bytes(static_cast<char>(n)) } });
	}, kShortPeriod, log.sink());
	refresher.start();
	CHECK(testing::wait_until([&] { return log.count() >= 3; }));

	refresher.stop();
	const std::size_t reports_at_stop = log.count();
	const std::size_t keys_at_stop = ring.size();
	const int calls_at_stop = calls.load();
	sleep_ms(80);
	CHECK_EQ(log.count(), reports_at_stop);
	CHECK_EQ(ring.size(), keys_at_stop);
	CHECK(calls.load() <= calls_at_stop + 1);	//stop の時点でワーカーに渡っていた 1 回は走りうるが、結果は捨てる

	const std::vector<PasetoRefreshReport> reports = log.all();
	bool all_ok = true;
	for (const PasetoRefreshReport& r : reports) all_ok = all_ok && r.ok && r.merged.added == 1u;
	CHECK(all_ok);
	CHECK(!reports.empty() && reports.back().total == keys_at_stop);

	refresher.start();	//stop の後の start は何もしない
	sleep_ms(50);
	CHECK(calls.load() <= calls_at_stop + 1);
	CHECK_EQ(log.count(), reports_at_stop);
}

TEST(paseto_refresh_no_overlap, "PASETO 鍵の定期取得: 前の取得が終わるまで次の周期の取得を重ねない") {
	Latch latch;
	std::atomic<int> calls{ 0 };
	std::atomic<int> running{ 0 };
	std::atomic<int> max_running{ 0 };
	ReportLog log;
	LoopThread lt;
	ThreadPool pool(4);
	PasetoKeyRing ring;
	PasetoKeyRefresher refresher(lt.loop(), pool, ring, [&] {
		++calls;
		const int now = ++running;
		int seen = max_running.load();
		while (now > seen && !max_running.compare_exchange_weak(seen, now)) {}
		latch.wait();
		--running;
		return key_set_body({ { "v1", key_bytes('\x01') } });
	}, std::chrono::milliseconds(5), log.sink());
	refresher.start();
	CHECK(testing::wait_until([&] { return calls.load() == 1; }));
	sleep_ms(80);	//周期 16 回分。どれも前の取得が残っているので飛ばす
	CHECK_EQ(calls.load(), 1);
	CHECK_EQ(log.count(), 0u);

	latch.release();
	CHECK(testing::wait_until([&] { return calls.load() >= 3 && log.count() >= 3; }));	//終われば次の周期から再開する
	refresher.stop();
	CHECK_EQ(max_running.load(), 1);
}

TEST(paseto_refresh_stop_discards_in_flight, "PASETO 鍵の定期取得: 取得中に stop すると待たずに戻り、その結果は鍵集合にも報告にも入れない") {
	Latch latch;
	std::atomic<int> calls{ 0 };
	std::atomic<bool> fetch_returned{ false };
	ReportLog log;
	LoopThread lt;
	auto pool = std::make_unique<ThreadPool>(1);
	PasetoKeyRing ring;
	PasetoKeyRefresher refresher(lt.loop(), *pool, ring, [&] {
		++calls;
		latch.wait();
		fetch_returned = true;
		return key_set_body({ { "late", key_bytes('\x04') } });
	}, kSixHours, log.sink());
	refresher.start();
	CHECK(testing::wait_until([&] { return calls.load() == 1; }));

	refresher.stop();	//取得の終わりを待たない
	CHECK(!fetch_returned.load());
	latch.release();
	pool.reset();	//受け付けた仕事 (取得の残り) を終えてから合流する
	CHECK(fetch_returned.load());
	CHECK_EQ(ring.size(), 0u);
	CHECK_EQ(log.count(), 0u);
}

TEST(paseto_refresh_stop_inside_report, "PASETO 鍵の定期取得: report の中から stop しても止まり、以後は報告しない") {
	std::atomic<int> reports{ 0 };
	LoopThread lt;
	ThreadPool pool(1);
	PasetoKeyRing ring;
	//report はワーカーで走るので、unique_ptr の変数ではなく start 前に写した生ポインタだけを読む
	//(下の reset が変数に書くのと競合させない)。
	PasetoKeyRefresher* self = nullptr;
	auto refresher = std::make_unique<PasetoKeyRefresher>(lt.loop(), pool, ring, [] {
		return key_set_body({ { "v1", key_bytes('\x01') } });
	}, std::chrono::milliseconds(5), [&](const PasetoRefreshReport&) {
		++reports;
		self->stop();
	});
	self = refresher.get();
	refresher->start();
	CHECK(testing::wait_until([&] { return reports.load() >= 1; }));
	sleep_ms(60);
	CHECK_EQ(reports.load(), 1);
	CHECK_EQ(ring.size(), 1u);
	refresher.reset();	//2 回目の stop (破棄) は何もしない
}

TEST(paseto_refresh_queue_full, "PASETO 鍵の定期取得: ワーカーの待ち行列が満杯なら取得せずに失敗を報告する") {
	Latch latch;
	std::atomic<bool> blocker_started{ false };
	std::atomic<int> calls{ 0 };
	ReportLog log;
	LoopThread lt;
	ThreadPool pool(1, 1);
	PasetoKeyRing ring;
	CHECK(pool.submit([&] {
		blocker_started = true;
		latch.wait();
	}));
	CHECK(testing::wait_until([&] { return blocker_started.load(); }));
	CHECK(pool.submit([] {}));	//待ち行列 (上限 1) を埋める
	{
		PasetoKeyRefresher refresher(lt.loop(), pool, ring, [&calls] {
			++calls;
			return Json::object();
		}, kSixHours, log.sink());
		refresher.start();
		CHECK(testing::wait_until([&] { return log.count() == 1; }));
	}
	latch.release();
	const std::vector<PasetoRefreshReport> reports = log.all();
	CHECK(reports.size() == 1 && !reports[0].ok && !reports[0].error.empty() && reports[0].total == 0u);
	CHECK_EQ(calls.load(), 0);
}

TEST(paseto_refresh_arguments, "PASETO 鍵の定期取得: 取得関数が空・周期が 1ms 未満か int に収まらないなら作らない") {
	LoopThread lt;
	ThreadPool pool(1);
	PasetoKeyRing ring;
	const PasetoKeyRefresher::Fetch fetch = [] { return Json::object(); };
	const std::chrono::milliseconds too_long(static_cast<std::int64_t>(std::numeric_limits<int>::max()) + 1);
	CHECK_THROWS(PasetoKeyRefresher(lt.loop(), pool, ring, PasetoKeyRefresher::Fetch(), kSixHours));
	CHECK_THROWS(PasetoKeyRefresher(lt.loop(), pool, ring, fetch, std::chrono::milliseconds(0)));
	CHECK_THROWS(PasetoKeyRefresher(lt.loop(), pool, ring, fetch, std::chrono::milliseconds(-1)));
	CHECK_THROWS(PasetoKeyRefresher(lt.loop(), pool, ring, fetch, too_long));

	//6 時間 (21,600,000 ms) と int の上限は受ける。start しなければ取得しない
	PasetoKeyRefresher six_hours(lt.loop(), pool, ring, fetch, kSixHours);
	PasetoKeyRefresher longest(lt.loop(), pool, ring, fetch, std::chrono::milliseconds(std::numeric_limits<int>::max()));
	CHECK_EQ(ring.size(), 0u);
}
