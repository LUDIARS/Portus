// Domain: service-chain
#pragma once
//チェーンを JSON で運ぶ形 (AIFormat protocol/chain-carriage.md)。画面の HTTPS と WebSocket、一回の仕事で終わる子プロセス
//  入出力と認証を持たず、文字列との変換だけを行う。中身の決まりは chain_message.hpp、受付は chain_host.hpp のまま
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "portus/chain_host.hpp"
#include "portus/chain_message.hpp"

namespace portus {

inline constexpr std::size_t kChainJsonMaxBytes = 1024 * 1024;	//メッセージ 1 つ、一行、要求の本文 1 つの上限
//JSON で答える台帳の ChainHostOptions::max_body_bytes。封筒を包む分を引いてある
inline constexpr std::size_t kChainJsonMaxEnvelopeBytes = kChainJsonMaxBytes - 128;

//CBOR の規則と同じ範囲の JSON だけを受ける。小数、±(2^53 - 1) の外の整数、二度出る key、対にならないサロゲート、深さと数の超過を拒否する
ChainParsed<Json> parse_chain_json(std::string_view text, std::size_t max_bytes = kChainJsonMaxBytes) noexcept;

//要求を断るときの中身。code は CHAIN_BUSY か、契約が決めた名前
struct ChainNotice {
	std::string code;
	bool retryable = false;
	std::string message;	//人が読む説明。1024 bytes までに切る
	bool operator==(const ChainNotice&) const = default;
};
ChainNotice chain_notice(ChainError error);

//チェーンを始める要求。HTTPS の本文と、子プロセスへ渡す最初の一行で同じ
struct ChainStart {
	Json params;	//ctx を含む全体。chain_request_digest に渡す
	ChainContext context;
};
ChainParsed<ChainStart> parse_chain_start(std::string_view text) noexcept;

//---- 画面: HTTPS

struct ChainHttpAnswer {
	int status = 200;
	std::string body;	//application/json
};
int chain_http_status(ChainError error);
//受付の答え (response か error)。封筒は pending でも failed でも 200
ChainHttpAnswer chain_http_answer(const ChainOutgoing& frame);
ChainHttpAnswer chain_http_refusal(ChainError error);
ChainHttpAnswer chain_http_refusal(int status, const ChainNotice& notice);	//契約の error。status は API の定義が決める
ChainHttpAnswer chain_http_cancel_answer(const CancelChainReply& reply);

//GET /api/chains/{chain}/{call}?afterSeq=<整数>。query は ? より後の、復号していない文字列。afterSeq のほかは受けない
ChainParsed<ReadChainRequest> parse_chain_http_read(std::string_view chain, std::string_view call, std::string_view query) noexcept;
//POST /api/chains/{chain}/{call}/cancel
ChainParsed<CancelChainRequest> parse_chain_http_cancel(std::string_view chain, std::string_view call, std::string_view body) noexcept;

//---- 画面: WebSocket (text のメッセージ)

struct ChainScreenMessage {
	enum class Kind {
		other,		//チェーンのメッセージではない。相乗りしているほかの用途へ渡す
		request,	//ReadChain か CancelChain
		refused,	//番号は読めたが、中身が形に合わない。chain_screen_error で答える
		broken,		//知らない chain. の種別か、番号が読めない。接続を切る
	};
	Kind kind = Kind::other;
	std::uint32_t request_id = 0;	//request と refused のとき。応答か push を待っている番号と重なったら、接続を切る
	std::variant<std::monostate, ReadChainRequest, CancelChainRequest> request;
	std::string problem;	//refused と broken の理由。値の中身は入れない
};
ChainScreenMessage parse_chain_screen_message(std::string_view text) noexcept;

//ChainHostOutput::frames の 1 つを、メッセージにする
std::string chain_screen_message(const ChainOutgoing& frame);
std::string chain_screen_error(std::uint32_t request_id, const ChainNotice& notice);
std::string chain_screen_cancel_answer(std::uint32_t request_id, const CancelChainReply& reply);

//---- 子プロセス (一行に JSON 一つ。どの行も改行まで含めて返す)

//子プロセス: 最初の一行は parse_chain_start で読む。それより後の一行は、取消だけ
struct ChainLineCancel {
	std::string cancel_id;
	std::string reason;
	bool operator==(const ChainLineCancel&) const = default;
};
ChainParsed<ChainLineCancel> parse_chain_line_cancel(std::string_view line) noexcept;
std::string chain_line(const ChainOutgoing& frame);
std::string chain_line_error(const ChainNotice& notice);

//起動する側。答えは ChainCall::apply に渡す
//  終端の封筒を受け取る前に子プロセスが終わったら、終了コードによらず、呼び出しの単位を failed (interrupted、effect は unknown) にする
std::string chain_line_start(const Json& params);
std::string chain_line_cancel(const ChainLineCancel& cancel);
struct ChainLine {
	enum class Kind { response, push, error };
	Kind kind = Kind::error;
	std::optional<ChainEnvelope> envelope;	//response と push のとき
	std::optional<ChainNotice> notice;		//error のとき
};
ChainParsed<ChainLine> parse_chain_line(std::string_view line) noexcept;

//届いた塊を行に分ける。Windows の改行 (CRLF) も受ける。長すぎる行に当たったら failed になり、それ以後は何も返さない
class ChainLineReader {
public:
	explicit ChainLineReader(std::size_t max_bytes = kChainJsonMaxBytes) : max_bytes_(max_bytes) {}

	void append(std::string_view chunk);
	std::optional<std::string> next();	//改行を除いた一行
	bool failed() const { return failed_; }
	bool partial() const { return !failed_ && position_ < buffer_.size(); }	//改行の来ていない残りがある

private:
	std::size_t max_bytes_;
	std::string buffer_;
	std::size_t position_ = 0;	//取り出し済みの長さ
	std::size_t scanned_ = 0;	//改行が無いと分かっている所まで
	bool failed_ = false;
};

}
