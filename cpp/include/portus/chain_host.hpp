// Domain: service-chain
#pragma once
//呼ばれた側の受付台帳 (AIFormat protocol/stateful-process-chain.md「規定時間と pending」「push」「同じ要求の識別」「状態と操作」)
//  受付・規定時間での応答・push・ReadChain・CancelChain・期限・保持・識別の記録を持つ。送るものは ChainHostOutput に積み、
//  送受信・認証・保存は呼び出し側が行う。時刻 (UNIX エポックのミリ秒) は引数で受ける
//  Thread-safety: not thread-safe。イベントループか strand 1 つから使う
//
//使い方: 認証・権限・params の検査を済ませてから accept を呼ぶ。started なら tree(key) を進め、進めるたびに flush を呼ぶ
//  next_due の時刻に poll を呼ぶ。どの呼び出しの後も ChainHostOutput の中身を処理する
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "portus/chain_envelope_split.hpp"
#include "portus/chain_tree.hpp"
#include "portus/service_frame.hpp"

namespace portus {

inline constexpr std::int64_t kChainDefaultWaitMs = 1000;
inline constexpr std::int64_t kChainMaxWaitMs = 10000;
inline constexpr std::int64_t kChainDefaultRetainMs = 3600000;
inline constexpr std::int64_t kChainIdentityMs = 86400000;	//終端から、識別の記録を残す時間

//操作ごとの宣言 (API の定義に書く値)
struct ChainOperation {
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 1;
	std::string root_name;
	std::int64_t wait_ms = kChainDefaultWaitMs;
	std::int64_t timeout_ms = 0;	//既定は無い。必ず宣言する
	std::int64_t retain_ms = kChainDefaultRetainMs;
	bool durable = false;		//再起動の後も残す。副作用のある操作は true。cancel の答えも、save を済ませてから送る
	bool cancellable = false;	//CancelChain を受ける。契約が自分の取消を持つなら false のまま
	bool read_only = false;		//副作用が無い
	std::size_t required_units = 1;	//必ず作る単位の数 (根を含む)
	std::size_t required_depth = 1;	//必ず作る深さ (根が 1)
};

//認証した呼び出し元。検証が済んだ値だけを入れる
struct ChainPeer {
	std::string service;
	std::string subject;	//利用者。いなければ空
};

struct ChainKey {
	std::string service;
	std::string chain;
	std::string call;
	auto operator<=>(const ChainKey&) const = default;
};

//答えと push の届け先
struct ChainDestination {
	std::uint64_t connection = 0;	//呼び出し側が付ける、接続ごとに使い回さない番号
	std::uint32_t request_id = 0;
	ChainEncoding encoding = ChainEncoding::cbor;
	bool operator==(const ChainDestination&) const = default;
};

struct ChainOutgoing {
	ChainDestination to;
	ServiceFrameKind kind = ServiceFrameKind::response;	//response・push・error
	std::string body;									//error では空
	std::optional<ChainError> error;					//error のとき
};

struct ChainHostOutput {
	std::vector<ChainOutgoing> frames;	//この順に送る
	std::vector<ChainKey> check;		//台帳が木を止めた。take_stops を見る
	std::vector<ChainKey> save;			//durable の未保存の変化がある。record を保存し、saved を呼ぶまで何も送らない
	std::vector<ChainKey> forget;		//識別の記録も要らなくなった。保存した record を消してよい
};

struct ChainAdmission {
	enum class Kind {
		started,	//新しく受け付けた。根を始める
		existing,	//同じ要求。実行しない (今の封筒で答える)
		refused,	//error で断る
	};
	Kind kind = Kind::refused;
	ChainError error = ChainError::unavailable;	//refused のとき
};

struct ChainHostOptions {
	std::size_t max_body_bytes = kServiceFrameDefaultMaxLength - kServiceFrameMinLength;	//response と push の body の上限
	std::size_t max_active = 1024;				//終端でないチェーンの数
	std::size_t max_active_per_service = 256;	//1 つの呼び出し元の分
	std::size_t max_records = 65536;			//識別の記録の数 (保持しているチェーンを含む)
	std::size_t max_total_bytes = 256 * 1024 * 1024;	//保持している result と data の合計。超えている間は新しい受付を断る
	std::size_t max_chain_bytes = 4 * 1024 * 1024;		//1 つのチェーンの分
	std::int64_t push_delay_ms = 200;	//開始や追加だけの変化をまとめる時間 (1000 まで)
	std::function<bool(const std::string& subject)> subject_valid;	//送る直前に呼ぶ。偽なら失効として扱う。空なら確かめない
};

//再起動の後に戻すための記録。Json にして保存する
struct ChainRecord {
	ChainKey key;
	std::string subject;
	std::string digest;	//要求の内容 (chain_request_digest)
	std::int64_t deadline_ms = 0;
	std::optional<std::int64_t> finished_at_ms;
	std::string cancel_id;
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 0;
	ChainEnvelope envelope;	//全単位
};
Json to_json(const ChainRecord& record);
ChainParsed<ChainRecord> parse_chain_record(const Json& json) noexcept;

//同じ要求かどうかを比べる値 (SHA-256 の小文字 hex)。ctx と、excluded に書いた最上位の key (契約が ctx の外に置いた waitMs など) を除く
//  params が CBOR にできなければ空
std::string chain_request_digest(std::uint16_t operation, std::uint16_t contract_version, const Json& params, const std::vector<std::string>& excluded = {});

class ChainHost {
public:
	explicit ChainHost(ChainHostOptions options = {});
	ChainHost(const ChainHost&) = delete;
	ChainHost& operator=(const ChainHost&) = delete;

	[[nodiscard]] ChainAdmission accept(const ChainPeer& peer, const ChainOperation& operation, const ChainContext& context, std::string digest,
		const ChainDestination& from, std::int64_t now_ms, ChainHostOutput& out);
	//断るときだけ error を返す
	[[nodiscard]] std::optional<ChainError> read(const ChainPeer& peer, const ReadChainRequest& request, const ChainDestination& from, std::int64_t now_ms, ChainHostOutput& out);
	struct CancelResult {
		std::optional<ChainError> error;
		CancelChainReply reply;	//error が無いとき
	};
	[[nodiscard]] CancelResult cancel(const ChainPeer& peer, const CancelChainRequest& request, std::int64_t now_ms, ChainHostOutput& out);

	//無ければ nullptr (保持が終わった)。進めたら flush を呼ぶ
	ChainTree* tree(const ChainKey& key);
	void flush(const ChainKey& key, std::int64_t now_ms, ChainHostOutput& out);
	void poll(std::int64_t now_ms, ChainHostOutput& out);
	std::optional<std::int64_t> next_due() const;

	//ほかのサービスを呼ぶときの ctx。答える前なら残りの規定時間、期限は戻る分だけ早くする
	std::optional<ChainContext> child_context(const ChainKey& key, const std::string& unit, std::size_t unit_limit, std::int64_t now_ms) const;

	void set_writable(std::uint64_t connection, bool writable, std::int64_t now_ms, ChainHostOutput& out);	//送信待ちが溜まったら false。その間の変化は最新の行にまとまる
	void drop_connection(std::uint64_t connection);	//仕事は続ける
	void revoke_subject(const std::string& subject, std::int64_t now_ms, ChainHostOutput& out);
	void revoke_all_subjects(std::int64_t now_ms, ChainHostOutput& out);	//Cernere とのセッションが切れた

	//durable の保存
	std::optional<ChainRecord> record(const ChainKey& key) const;
	void saved(const ChainKey& key, std::uint64_t seq, std::int64_t now_ms, ChainHostOutput& out);
	//起動時に、受付を始める前に呼ぶ。途中だったチェーンは interrupted で終える。偽なら記録が使えない
	[[nodiscard]] bool restore(const ChainRecord& record, const ChainOperation& operation, std::int64_t now_ms, ChainHostOutput& out);

	std::size_t active() const { return active_; }
	std::size_t retained_bytes() const { return total_bytes_; }

private:
	struct Waiting {	//まだ答えていない要求
		ChainDestination to;
		std::int64_t due_ms = 0;
		std::uint64_t after_seq = 0;
		bool after_revoke = false;	//失効の後に、認証し直して来た要求
	};
	struct Target {	//push の届け先
		ChainDestination to;
		bool answered = false;
		std::uint64_t sent_seq = 0;
		bool after_revoke = false;
	};
	struct Entry {
		Entry(std::string subject, const ChainOperation& operation, std::string digest, ChainTree tree)
			: subject(std::move(subject)), operation(operation), digest(std::move(digest)), tree(std::move(tree)) {}
		std::string subject;
		ChainOperation operation;
		std::string digest;
		ChainTree tree;
		std::int64_t deadline_ms = 0;
		std::optional<std::int64_t> finished_at_ms;
		std::string cancel_id;
		std::vector<Waiting> waiting;
		std::optional<Target> target;
		std::optional<std::int64_t> push_due_ms;
		std::uint64_t saved_seq = 0;
		std::size_t counted_bytes = 0;
		std::set<std::uint64_t> connections;	//この項目を指している接続
		bool subject_lost = false;	//利用者の証明が失効した。その前に来た要求へは、根の行だけを送る
		std::optional<std::int64_t> timer_ms;
	};
	struct Gone {
		std::string subject;
		std::int64_t until_ms = 0;
		bool durable = false;
	};
	using Entries = std::map<ChainKey, Entry>;

	ChainTreeOptions tree_options(const ChainOperation& operation, std::size_t unit_limit) const;
	std::optional<ChainError> refusal(const ChainKey& key, const ChainOperation& operation, const ChainContext& context, std::int64_t now_ms) const;
	std::optional<ChainError> find_for(const ChainPeer& peer, const ChainKey& key, Entries::iterator& found);
	void wait_for_answer(Entries::iterator at, const ChainDestination& from, std::int64_t due_ms, std::uint64_t after_seq);
	void advance(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out);
	void check_subject(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out);
	void note_progress(Entries::iterator at, std::int64_t now_ms);
	void answer(Entry& entry, const Waiting& waiting, ChainHostOutput& out);
	void answer_waiting(Entry& entry, std::int64_t now_ms, ChainHostOutput& out);
	void push_changes(Entry& entry, std::int64_t now_ms, ChainHostOutput& out);
	void send_pieces(const ChainDestination& to, ServiceFrameKind first, ChainEnvelope envelope, bool rest, ChainHostOutput& out) const;
	void set_timer(Entries::iterator at);
	void retire(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out);
	void lose_subject(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out);
	static bool unsaved(const Entry& entry) { return entry.operation.durable && entry.saved_seq < entry.tree.seq(); }
	bool blocked(const ChainDestination& to) const { return blocked_.contains(to.connection); }

	ChainHostOptions options_;
	Entries entries_;
	std::map<ChainKey, Gone> gone_;
	std::set<std::pair<std::int64_t, ChainKey>> gone_order_;
	std::set<std::pair<std::int64_t, ChainKey>> timers_;
	std::map<std::uint64_t, std::set<ChainKey>> by_connection_;
	std::set<std::uint64_t> blocked_;
	std::map<std::string, std::size_t, std::less<>> active_by_service_;
	std::size_t active_ = 0;
	std::size_t total_bytes_ = 0;
};

}
