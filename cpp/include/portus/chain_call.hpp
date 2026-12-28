// Domain: service-chain
#pragma once
//呼ぶ側が持つ、待っているチェーン 1 つと、接続 1 本の受信の振り分け (AIFormat protocol/stateful-process-chain.md、service-transport.md「push」)
//  Thread-safety: not thread-safe。接続と同じスレッド (イベントループか strand) から使う
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "portus/chain_message.hpp"
#include "portus/service_frame.hpp"

namespace portus {

//相手の操作の宣言と、通信の分
struct ChainCallTiming {
	std::int64_t wait_ms = 1000;
	std::int64_t timeout_ms = 0;
	std::int64_t margin_ms = 2000;	//通信の分。答えも終端も、これだけ余分に待ってから確かめる
	std::size_t max_bytes = 8 * 1024 * 1024;	//受け取って持つ result・data・req の合計。超えたら相手の誤りとして扱う
};

//受け取った封筒を重ねて、今の姿を持つ
class ChainCall {
public:
	ChainCall(const ChainContext& context, const ChainCallTiming& timing, std::int64_t now_ms);

	enum class Applied {
		advanced,	//新しい行が入ったか、終わった
		nothing_new,
		other_chain,	//chain か call が違う
		broken,		//相手の誤り (確定した行の書き換え、終わった後の別の終わり方、渡した unitLimit や大きさの超過)
	};
	Applied apply(const ChainEnvelope& envelope, std::int64_t now_ms);

	bool finished() const { return state_ != ChainState::pending; }
	ChainState state() const { return state_; }
	const ChainContext& context() const { return context_; }
	const std::optional<Json>& data() const { return data_; }
	const std::map<std::string, ChainUnit>& units() const { return units_; }
	const ChainUnit* root() const;

	//切断した後や、待っても来ないときに送る ReadChain。最後に受け取った seq を入れる
	ReadChainRequest read_request() const { return { context_.chain, context_.call, read_seq_ }; }
	//この時刻までに何も来なければ、結果は不明として ReadChain で確かめる。終わっていれば無い
	std::optional<std::int64_t> check_due() const;
	//ReadChain を送ったら呼ぶ。答えを待つ時刻を延ばす
	void read_sent(std::int64_t now_ms);

private:
	ChainContext context_;
	ChainCallTiming timing_;
	bool charge(const std::string& slot, std::size_t bytes);

	std::map<std::string, ChainUnit> units_;
	std::map<std::string, std::size_t> sizes_;	//単位ごとの値の大きさ。data は空文字列のキー
	std::size_t total_bytes_ = 0;
	std::optional<Json> data_;
	ChainState state_ = ChainState::pending;
	std::uint64_t read_seq_ = 0;
	std::int64_t check_ms_ = 0;
	std::int64_t finish_ms_ = 0;	//完了の期限に、通信の分を足した時刻
};

//サービス間の接続 1 本の requestId と、待っているチェーンの対応
//  番号は 1〜65535 を巡回する。終端を受け取るか、同じ接続で届け先が移るまで、使い回さない (service-transport.md「16 bit requestId」「push」)
class ChainInbox {
public:
	//assembling は、その番号への応答か push の再構築が途中かを答える (ServiceFrameReassembler::assembling)。届け先が移っても、途中の番号は放さない
	explicit ChainInbox(std::function<bool(std::uint16_t request_id)> assembling = {}) : assembling_(std::move(assembling)) {}

	//チェーンの操作に使う番号を取る。待っている番号とは重ならない。空きが無ければ 0
	//  waiting が kServiceRequestIdSoftLimit に達したら goaway を送り、新しい要求は新しい接続で出す
	[[nodiscard]] std::uint16_t open(const std::shared_ptr<ChainCall>& call) { return open_slot(call, false); }
	//ReadChain に使う番号を取る。答えを受け取ると、push の届け先もこの番号へ移る
	[[nodiscard]] std::uint16_t open_read(const std::shared_ptr<ChainCall>& call) { return open_slot(call, true); }
	//チェーンでない要求の番号も、同じ接続では重ならないようにここから取る。答えを受け取ったら close する。待つのをやめるときは give_up
	[[nodiscard]] std::uint16_t open_plain();
	void close_plain(std::uint16_t request_id);
	//待つのをやめる。番号は終端が届くまで放さず、届いた物は on_given_up で捨てる
	void give_up(std::uint16_t request_id);

	//届いた答えを解析する前に、何への答えかを引く
	enum class Waits {
		nothing,	//出していないか、終わった番号。接続を切る
		chain,		//封筒を読んで on_response / on_push へ
		plain,		//チェーンでない要求 (CancelChain など)。形は呼び出し側が知っている
		given_up,	//待つのをやめた。body を読まずに on_given_up へ
	};
	Waits waits_for(std::uint16_t request_id) const;

	enum class Verdict {
		advanced,	//call が進んだ
		ignored,	//捨てた。接続は保つ
		broken,		//相手の誤り。接続を切る
	};
	struct Received {
		Verdict verdict = Verdict::ignored;
		std::shared_ptr<ChainCall> call;	//番号に対応するもの。無ければ空
		bool read = false;	//ReadChain への答えだった。error でも、元の要求が断られたとは限らない (結果は不明のまま)
	};
	Received on_response(std::uint16_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms);
	Received on_push(std::uint16_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms);
	//error フレーム。番号は使い終わる。broken は待っていない番号
	Received on_error(std::uint16_t request_id);
	//待つのをやめた番号に届いた物を捨てる。end_stream はフレームの END_STREAM (error では常に立つ)
	Verdict on_given_up(std::uint16_t request_id, ServiceFrameKind kind, bool end_stream);
	//接続が切れた。まだ終わっていないチェーン (張り直した接続で ReadChain を送る)
	std::vector<std::shared_ptr<ChainCall>> on_disconnect();

	std::size_t waiting() const { return slots_.size(); }

private:
	struct Slot {
		std::shared_ptr<ChainCall> call;	//チェーンでない要求では空
		bool read = false;
		bool answered = false;
		std::uint64_t order = 0;
		bool moved = false;	//届け先が、後の要求へ移った
		bool given_up = false;
	};
	std::uint16_t open_slot(const std::shared_ptr<ChainCall>& call, bool read);
	std::uint16_t take_id();
	bool assembling(std::uint16_t request_id) const { return assembling_ && assembling_(request_id); }
	void release_older(const std::shared_ptr<ChainCall>& call, std::uint64_t order);

	std::function<bool(std::uint16_t request_id)> assembling_;
	std::map<std::uint16_t, Slot> slots_;
	std::uint16_t next_id_ = 1;
	std::uint64_t next_order_ = 1;
};

}
