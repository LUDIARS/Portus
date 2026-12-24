// Domain: foundation-runtime
#pragma once
//PASETO の公開鍵の定期取得。取得関数をワーカーで呼び、読めた鍵を PasetoKeyRing へ足す
//  取得先 (Cernere の経路名・URL)、周期の値、ログの文言は呼び出し側が決めて渡す。Portus は取得の繰り返しと失敗時の扱いだけを持つ
#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "portus/json.hpp"
#include "portus/paseto.hpp"

namespace portus {

class EventLoop;
class ThreadPool;

//1 回の取得の結果
struct PasetoRefreshReport {
	bool ok = false;						//取得・鍵配布 JSON の読み取り・鍵集合への追加まで通った
	std::string error;						//ok でないときの理由 (取得関数の例外の what など。鍵集合は変えていない)
	std::vector<PasetoSkippedKey> skipped;	//鍵配布 JSON から採らなかった要素 (復号して 32 バイトでない)
	PasetoMergeResult merged;				//新しく入れた kid の数・置き換えた数・入れなかった kid
	std::size_t total = 0;					//報告の時点の鍵集合の kid の数
};

//PasetoKeyRing を周期的に更新する。Node 版 Aedilis の startAuth (起動時に 1 回、以後 6 時間ごと) に当たる
//  - start で 1 回すぐに取得し、以後 period ごとに取得する。タイマーはループスレッドで張り、取得はワーカー (pool) で行う
//  - 前の取得が終わっていなければ、その周期の取得は飛ばす (同時に 2 本走らせない)
//  - fetch が例外を投げたとき・鍵配布 JSON が読めないときは鍵集合を変えない (既存の鍵で検証を続ける)。鍵は消さない
//  - report は 1 回の取得ごとに 1 回、ワーカー (ワーカー待ち行列が満杯で渡せなかったときはループスレッド) から呼ぶ。同時には呼ばない
//寿命: loop・pool・ring は refresher より長く生かす。fetch は stop の後も走り終えるまで生きるので、参照で掴む物も同じだけ生かす (値で掴む)
class PasetoKeyRefresher {
public:
	using Fetch = std::function<Json()>;	//鍵配布 JSON ({"keys":[...]}) を返す。失敗は例外 (fetch_json の HttpError など)
	using Report = std::function<void(const PasetoRefreshReport&)>;

	//fetch が空、period が 1ms 未満か int に収まらない (EventLoop::set_timer の上限) なら std::invalid_argument
	PasetoKeyRefresher(EventLoop& loop, ThreadPool& pool, PasetoKeyRing& ring, Fetch fetch, std::chrono::milliseconds period,
		Report report = {});
	~PasetoKeyRefresher();	//stop と同じ
	PasetoKeyRefresher(const PasetoKeyRefresher&) = delete;
	PasetoKeyRefresher& operator=(const PasetoKeyRefresher&) = delete;

	//どのスレッドから呼んでもよい (ループが回っていなければその場で、回っていればループへ渡す)。2 回目以降と stop の後は何もしない
	void start();

	//タイマーを止め、以後 ring と report に触れない。取得中なら結果を捨てる (fetch 自体は取り消せないので走り終えるまで待たない)
	//  report の途中なら、その report が戻るまで待つ。report の中から呼んでもよい。2 回目以降は何もしない
	//  ループの上で呼ぶと report の終わりを待つ間ループが止まるので、report の中で dispatch_sync しない (post を使う)
	void stop();

private:
	struct Impl;
	std::shared_ptr<Impl> impl_;
};

}
