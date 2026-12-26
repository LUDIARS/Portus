// Domain: service-chain
#pragma once
//呼ばれた側が持つ、作業の単位の木 1 つ (AIFormat protocol/stateful-process-chain.md「木」「単位の状態」)
//  状態の進み方・失敗と取消の伝わり方・上限・seq の付け方を決める。時刻は引数で受け、入出力もスレッドも持たない
//  Thread-safety: not thread-safe。1 つの根を触るのは 1 つのスレッド (イベントループか strand) だけにする
//
//使い方: add で単位を足し、take_ready で始めてよい単位を受け取って start する。自分の分が終わったら finish か fail を呼ぶ
//  子を待つ・親を終端にする・後ろの単位を skipped にする、は木が行う。take_stops で受け取った単位は、作業を止めて confirm_cancelled を呼ぶ
//  (止まらず終わったなら finish か fail のままでよい)
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "portus/chain_message.hpp"

namespace portus {

struct ChainTreeOptions {
	std::size_t unit_limit = kChainMaxUnits;	//ctx の unitLimit。根を含む
	std::size_t max_value_bytes = 256 * 1024;	//result・data・req.input の 1 つの大きさ (CBOR)
	std::size_t max_total_bytes = 4 * 1024 * 1024;	//それらの合計
	bool read_only = false;	//副作用の無い操作。effect を書かずに成功した単位を none と数える (偽なら unknown と数える)
};

struct UnitSpec {
	std::string name;
	std::string key;	//並列の単位を見分ける対象。無ければ空
	std::string after;	//待つ兄弟の unit。無ければ空 (並列)
	bool required = true;					//偽なら、失敗しても親と後ろの単位を続ける
	bool stop_siblings_on_failure = false;	//必須の子が 1 つ失敗したら、ほかの子も止める (この単位の下での話)
	bool start = false;						//始めてよい状態なら、足すと同時に始める
	std::optional<UnitRequest> req;			//ほかのサービスを呼ぶ単位。この単位の下には相手だけが足す
	std::size_t call_unit_limit = 0;		//呼ぶ相手に渡す unitLimit (この単位自身を含む)。req があるときは 1 以上
};

enum class ChainChange {
	ok,
	no_unit,		//その unit は無い
	wrong_state,	//今の状態ではできない (終端、始まっていない、取消の後の追加など)
	invalid,		//引数が仕様に反する (after が兄弟でない、名前の形、封筒の相手が違うなど)
	too_large,		//大きさか入れ子 (12) の上限を超えるか、CBOR にできない。値は入れていない
	limit,			//単位の数か深さの上限。足さずに、親の失敗 (unit-limit) を記録した
};

//保存した木が途中だったときの扱い
enum class ChainRestore {
	interrupt,	//interrupted で終える
	resume,		//続きを進める。続けられない木 (can_resume) は interrupted で終える
};

class ChainTree {
public:
	//根は accepted で始まる。name は根の単位の名前。chain・call は検証済みのもの
	ChainTree(std::string chain, std::string call, std::string name, const ChainTreeOptions& options);
	//保存しておいた封筒の全体から戻す。封筒に根の行が無ければ空
	//  続ける木では、動いていた単位は自分の分が終わっていないものとして残り、始めていない単位は take_ready に出直す。単位はもう足せない
	//  封筒に無いことは戻らない。どの単位も必須 (required) になり、終わる前に呼んだ cancel と、子を待っている単位の finish・fail は忘れる
	static std::optional<ChainTree> restore(const ChainEnvelope& saved, const ChainTreeOptions& options, std::int64_t now_ms, ChainRestore how = ChainRestore::interrupt);
	//作り直した木を、保存しておいた封筒の続きにする。同じ行は前の番号のまま、変わった行と新しい行は続きの番号になる
	//  保存した単位が無い、名前か key が違う、終わっていた単位の終わり方が違う、のどれかなら偽。相手はもう受け取っているかもしれないので、この木は使わない
	[[nodiscard]] bool continue_from(const ChainEnvelope& saved);

	struct Added {
		ChainChange change = ChainChange::ok;
		std::string unit;	//足せたときの識別
	};
	[[nodiscard]] Added add(std::string_view parent, const UnitSpec& spec, std::int64_t now_ms);
	[[nodiscard]] ChainChange start(std::string_view unit, std::int64_t now_ms);

	//その単位の自分の分の結果。子が残っていても入れてよい。一度だけ。根には set_data を使う
	[[nodiscard]] ChainChange set_result(std::string_view unit, Json result);
	//根の結果 (map)。根が終端になるまで置き換えられる
	[[nodiscard]] ChainChange set_data(Json data, std::int64_t now_ms);
	//自分の分が終わった。子がすべて終端になったら、この単位も終端になる。根は data が入るまで待つ
	//  effect は成功した単位の副作用。分からなければ書かない
	[[nodiscard]] ChainChange finish(std::string_view unit, std::int64_t now_ms, std::optional<UnitEffect> effect = std::nullopt);
	//自分の分が目的を果たせずに終わった。まだ始めていない子は skipped にし、動いている子を待ってから failed になる
	[[nodiscard]] ChainChange fail(std::string_view unit, ChainProblem problem, UnitEffect effect, std::int64_t now_ms);
	//作業が止まったことを確かめた
	[[nodiscard]] ChainChange confirm_cancelled(std::string_view unit, UnitEffect effect, std::int64_t now_ms);

	//相手の封筒の行を自分の木へ写す。filter は写す前の行ごとに呼ばれ、自分の呼び出し元に見せない項目を落とす (呼び出しの単位の行も含む)
	//  filter が変えてよいのは key・result・req・res・error の中身だけ。too_large は、大きすぎる result か req だけを落として残りを写した
	using RowFilter = std::function<void(ChainUnit&)>;
	[[nodiscard]] ChainChange observe(std::string_view unit, const ChainEnvelope& envelope, const RowFilter& filter, std::int64_t now_ms);
	//相手が error フレームで拒否した (kind は refused)
	[[nodiscard]] ChainChange refuse(std::string_view unit, std::uint16_t code, bool retryable, std::int64_t now_ms);

	//どれも、もう終端なら何もしない
	void cancel(std::int64_t now_ms);		//始めていない単位を skipped にし、動いている単位を take_stops に出す
	void expire(std::int64_t now_ms);		//完了の期限。確認を待たずに timed_out にする
	void revoke(std::int64_t now_ms);		//利用者の証明の失効。止まったら failed (subject-revoked) で終える

	//前に受け取ってから増えた、始めてよい単位。いくつ同時に始めるかは呼び出し側が決める
	std::vector<std::string> take_ready();
	//前に受け取ってから増えた、止めるべき単位 (ほかのサービスを呼ぶ単位なら、相手にも取消を送る)
	std::vector<std::string> take_stops();
	bool has_stops() const { return !stops_.empty(); }

	const std::string& chain() const { return chain_; }
	const std::string& call() const { return call_; }
	std::uint64_t seq() const { return seq_; }
	std::uint64_t urgent_seq() const { return urgent_seq_; }	//待たずに送る変化 (終端・result) の最後の番号
	ChainState state() const { return chain_state_of(root().row.status); }
	bool finished() const { return is_terminal(root().row.status); }
	bool cancel_requested() const { return cancel_requested_; }
	bool revoked() const { return revoked_; }
	std::size_t value_bytes() const { return value_bytes_; }
	std::size_t unit_count() const { return nodes_.size(); }
	std::size_t units_left() const;	//まだ足せる数。相手に渡した分を除く
	const ChainUnit* find(std::string_view unit) const;
	std::optional<std::size_t> call_limit(std::string_view unit) const;	//呼び出しの単位で、相手に渡す unitLimit。呼び出しでなければ空

	//seq が after_seq より大きい単位を、seq の順に入れた封筒
	ChainEnvelope envelope(std::uint64_t after_seq = 0) const;
	//根の行だけの封筒。data も入れない (subject-revoked の知らせ)
	ChainEnvelope root_only_envelope() const;

private:
	struct Node {
		ChainUnit row;
		std::size_t parent = 0;
		std::vector<std::size_t> children;	//自分が足した子。相手の行は入れない
		bool required = true;
		bool stop_siblings_on_failure = false;
		bool foreign = false;			//相手から写した行。parent は呼び出しの単位
		std::size_t granted = 0;		//呼び出しの単位で、相手に渡した数。呼び出しでなければ 0
		std::size_t foreign_rows = 0;	//呼び出しの単位で、写した行の数
		std::uint64_t remote_seq = 0;	//相手の行の番号
		bool own_done = false;
		bool own_cancelled = false;
		std::optional<ChainProblem> own_failure;
		std::optional<UnitEffect> own_effect;
		bool by_cancel = false;	//根の取消のために止めたか、始めなかった
		bool stop_told = false;
	};
	struct Outcome {
		UnitStatus status = UnitStatus::succeeded;
		std::optional<ChainProblem> error;
		std::optional<UnitEffect> effect;
		bool by_cancel = false;
	};

	ChainTree() = default;
	Node& root() { return nodes_.front(); }
	const Node& root() const { return nodes_.front(); }
	std::optional<std::size_t> index_of(std::string_view unit) const;
	std::size_t append(Node node);
	void touch(Node& node, bool urgent);
	bool charge(const Json& value);
	bool stopping() const { return cancel_requested_ || revoked_; }

	//tree_settle.cpp
	bool own_part_open(std::size_t index) const;
	bool is_ready(std::size_t index) const;
	bool misses_after(std::size_t index) const;	//待つ兄弟が、後ろを始めない終わり方をした
	void queue_ready(std::size_t index);
	void queue_ready_children(std::size_t index);
	void end(std::size_t index, Outcome outcome, std::int64_t now_ms);
	void child_ended(std::size_t index, std::int64_t now_ms);
	void try_settle(std::size_t index, std::int64_t now_ms);
	Outcome outcome_of(const Node& node) const;
	UnitEffect effect_of(const Node& node) const;
	void skip_unstarted_children(std::size_t index, bool by_cancel, std::int64_t now_ms);
	void fail_over_limit(std::size_t parent, std::int64_t now_ms);

	//tree_stop.cpp
	void stop(std::size_t index, bool by_cancel, std::int64_t now_ms);
	void tell_stop(std::size_t index);
	bool can_resume() const;
	void resume();
	void close_all(UnitStatus status, const std::optional<ChainProblem>& problem, std::int64_t now_ms);

	//tree_remote.cpp
	bool accepts_rows(const Node& call, const ChainEnvelope& envelope) const;
	bool keep_or_charge_values(ChainUnit& row, const ChainUnit* known);
	ChainChange copy_row(std::size_t call, ChainUnit row, const RowFilter& filter);
	void close_foreign_rows(std::size_t call, const std::string& kind, std::int64_t now_ms);

	std::string chain_;
	std::string call_;
	ChainTreeOptions options_;
	std::vector<Node> nodes_;	//足した順。先頭が根
	std::map<std::string, std::size_t, std::less<>> index_;
	std::optional<Json> data_;
	std::uint64_t seq_ = 0;
	std::uint64_t urgent_seq_ = 0;
	std::size_t value_bytes_ = 0;
	std::size_t data_bytes_ = 0;	//value_bytes_ のうち data の分
	bool cancel_requested_ = false;
	bool revoked_ = false;
	bool closing_ = false;	//close_all の間は、子の終わりで親を決めない
	std::vector<std::size_t> ready_;
	std::vector<std::size_t> stops_;
};

//相手の行から、名前・関係・状態・時刻・effect・error の種類だけを残す filter
void keep_chain_outline(ChainUnit& unit);

}
