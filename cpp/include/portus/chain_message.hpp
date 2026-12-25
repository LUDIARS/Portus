// Domain: service-chain
#pragma once
//ステートフルプロセスチェーンのメッセージ (AIFormat protocol/stateful-process-chain.md「メッセージ」)
//  Json との変換だけを持つ。サービス間では CBOR (portus/cbor.hpp)、画面へは JSON の文字列にして運ぶ
//  読み取りは厳しい: 知らない key・欠けた必須の key・型の違い・矛盾する組み合わせを拒否する
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "portus/chain_unit_id.hpp"
#include "portus/json.hpp"

namespace portus {

inline constexpr std::uint16_t kChainContractVersion = 1;
inline constexpr std::uint16_t kReadChainOperation = 0x0401;
inline constexpr std::uint16_t kCancelChainOperation = 0x0402;
inline constexpr std::int64_t kChainMaxMs = 86400000;

//error フレームの番号。要求そのものを拒否するときだけ使う
enum class ChainError : std::uint16_t {
	version_unsupported = 0x0401,
	unauthenticated = 0x0402,
	invalid_argument = 0x0403,
	forbidden = 0x0404,
	conflict = 0x0405,
	limit_exceeded = 0x0406,
	not_found = 0x0407,
	gone = 0x0408,
	cancel_unsupported = 0x0409,
	busy = 0x040a,
	unavailable = 0x040b,
};
const char* to_string(ChainError error);	//CHAIN_CONFLICT など
bool chain_error_retryable(ChainError error);

enum class UnitStatus { accepted, running, succeeded, failed, cancelled, timed_out, skipped };
const char* to_string(UnitStatus status);
bool is_terminal(UnitStatus status);

//封筒の根の状態。終端でない間は pending
enum class ChainState { pending, succeeded, failed, cancelled, timed_out };
const char* to_string(ChainState state);
ChainState chain_state_of(UnitStatus root);	//skipped は根では使わない (pending を返す)

//残った副作用
enum class UnitEffect { none, committed, partial, unknown };
const char* to_string(UnitEffect effect);

struct ChainProblem {
	std::string kind;	//Name
	bool retryable = false;
	std::optional<std::int64_t> retry_after_ms;
	bool operator==(const ChainProblem&) const = default;
};

//ほかのサービスを呼ぶ単位の、依頼と応答の記録。資格情報を入れない
struct UnitRequest {
	std::string to;		//サービスコード
	std::string operation;
	Json input = Json::object();
	bool operator==(const UnitRequest&) const = default;
};
struct UnitResponse {
	bool observed = false;
	std::optional<std::uint16_t> code;	//相手が error で拒否したときの番号
	bool operator==(const UnitResponse&) const = default;
};

//読み取りと同じ検査。自分で作った値を木に入れる前に使う
bool chain_problem_valid(const ChainProblem& problem);
bool unit_request_valid(const UnitRequest& request);

//単位の現在の姿 (trace の 1 行)
struct ChainUnit {
	std::string unit;
	std::string name;
	std::string key;	//無ければ空
	std::string after;	//無ければ空
	UnitStatus status = UnitStatus::accepted;
	std::uint64_t seq = 0;
	std::optional<std::int64_t> started_at_ms;	//UNIX エポックのミリ秒
	std::optional<std::int64_t> finished_at_ms;
	std::optional<UnitEffect> effect;
	std::optional<Json> result;
	std::optional<ChainProblem> error;
	std::optional<UnitRequest> req;
	std::optional<UnitResponse> res;
	bool operator==(const ChainUnit&) const = default;
};

struct ChainEnvelope {
	std::string chain;
	std::string call;
	std::uint64_t seq = 0;
	ChainState state = ChainState::pending;
	std::optional<Json> data;
	std::vector<ChainUnit> trace;	//seq の小さい順
	bool operator==(const ChainEnvelope&) const = default;
};

//要求の params の ctx
struct ChainContext {
	std::string chain;
	std::string call = "1";
	std::size_t unit_limit = kChainMaxUnits;	//call の単位自身を含む
	std::optional<std::int64_t> wait_ms;
	std::optional<std::int64_t> deadline_ms;	//UNIX エポックのミリ秒
	bool operator==(const ChainContext&) const = default;
};

struct ReadChainRequest {
	std::string chain;
	std::string call;
	std::uint64_t after_seq = 0;
	bool operator==(const ReadChainRequest&) const = default;
};

struct CancelChainRequest {
	std::string chain;
	std::string call;
	std::string cancel_id;
	std::string reason;
	bool operator==(const CancelChainRequest&) const = default;
};

enum class CancelDisposition { requested, already_requested, already_terminal };
const char* to_string(CancelDisposition disposition);

struct CancelChainReply {
	CancelDisposition disposition = CancelDisposition::requested;
	ChainState state = ChainState::pending;
	std::uint64_t seq = 0;
	bool operator==(const CancelChainReply&) const = default;
};

Json to_json(const ChainUnit& unit);
Json to_json(const ChainEnvelope& envelope);
Json to_json(const ChainContext& context);
Json to_json(const ReadChainRequest& request);
Json to_json(const CancelChainRequest& request);
Json to_json(const CancelChainReply& reply);

//読めなければ value が空で、problem に場所と理由 (値の中身は入れない。ログに出してよい)
template <class T>
struct ChainParsed {
	std::optional<T> value;
	std::string problem;
};

ChainParsed<ChainEnvelope> parse_chain_envelope(const Json& json) noexcept;
ChainParsed<ChainContext> parse_chain_context(const Json& json) noexcept;
ChainParsed<ReadChainRequest> parse_read_chain(const Json& json) noexcept;
ChainParsed<CancelChainRequest> parse_cancel_chain(const Json& json) noexcept;
ChainParsed<CancelChainReply> parse_cancel_chain_reply(const Json& json) noexcept;

}
