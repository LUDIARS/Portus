// Domain: service-chain
#pragma once
//呼ぶ側が持つ、待っているチェーン 1 つと、接続 1 本の受信の振り分け (AIFormat protocol/stateful-process-chain.md、service-transport.md「push」)
//  Thread-safety: not thread-safe。接続と同じスレッド (イベントループか strand) から使う
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "portus/chain_message.hpp"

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

//接続 1 本の requestId と、待っているチェーンの対応
class ChainInbox {
public:
	//チェーンの操作に使う番号を取る。待っている番号とは重ならない
	std::uint32_t open(const std::shared_ptr<ChainCall>& call) { return open_slot(call, false); }
	//ReadChain に使う番号を取る。答えを受け取ると、push の届け先もこの番号へ移る
	std::uint32_t open_read(const std::shared_ptr<ChainCall>& call) { return open_slot(call, true); }
	//チェーンでない要求の番号も、同じ接続では重ならないようにここから取る。答えを受け取ったら close する
	std::uint32_t open_plain();
	void close_plain(std::uint32_t request_id);

	//届いた答えを解析する前に、何への答えかを引く
	enum class Waits {
		nothing,	//待っていない。push なら捨て、response と error なら接続を切る
		chain,		//封筒を読んで on_response / on_push へ
		plain,		//チェーンでない要求 (CancelChain など)。形は呼び出し側が知っている
	};
	Waits waits_for(std::uint32_t request_id) const;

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
	Received on_response(std::uint32_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms);
	Received on_push(std::uint32_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms);
	//error フレーム。番号は使い終わる。broken は待っていない番号
	Received on_error(std::uint32_t request_id);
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
	};
	std::uint32_t open_slot(const std::shared_ptr<ChainCall>& call, bool read);
	std::uint32_t take_id();
	void release_older(const std::shared_ptr<ChainCall>& call, std::uint64_t order);

	std::map<std::uint32_t, Slot> slots_;
	std::uint32_t next_id_ = 1;
	std::uint64_t next_order_ = 1;
};

}
