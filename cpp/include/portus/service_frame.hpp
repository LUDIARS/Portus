// Domain: service-chain
#pragma once
//サービス間 transport のフレーム (AIFormat protocol/service-transport.md、wire v4)。入出力を持たず、バイト列だけを扱う
//  通常:   length:var15 | kind:u8 | requestId:u16BE | body                              | crc8:u8
//  分割:   length:var15 | kind:u8 | requestId:u16BE | fragment | firstId:u16BE | nextId:u16BE | crc8:u8
//  GOAWAY: length=0x08  | kind=0x47 | requestId=0x0000 | lastAcceptedId:u16BE | reasonCode:u16BE | crc8:u8
//  数値は符号なしの big-endian。CRC は末尾 1B の CRC-8/AUTOSAR (poly=0x2F, init=0xFF, xorout=0xFF)。
//  body のうち、認証の前に読むのは固定長の数値と長さ付きの bytes 列だけ。params と diagnostics は CBOR のまま渡し、ここでは解釈しない
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace portus {

inline constexpr std::string_view kServiceAlpn = "ludiars-service/4";		//wire v4。版 1〜3 とはつながらない
inline constexpr std::string_view kServiceSubprotocol = "ludiars-service.4";	//WebSocket subprotocol

inline constexpr std::size_t kServiceFrameMaxWireBytes = 32767;				//オンワイヤ物理フレーム上限 (length 自身を含む)
inline constexpr std::size_t kServiceFrameMaxLength = 32765;				//2B var15 の L 上限 (0xFFFD)
inline constexpr std::size_t kServiceFrameMinLength = 4;					//kind(1) + requestId(2) + crc8(1)
inline constexpr std::size_t kServiceFrameChunkMinLength = 9;				//kind(1) + requestId(2) + frag(>=1) + firstId(2) + nextId(2) + crc8(1)
inline constexpr std::size_t kServiceFrameChunkTrailerBytes = 4;			//firstId(2) + nextId(2)
inline constexpr std::size_t kServiceFrameMaxNormalBody = 32761;			//32767 - (2+1+2+1)
inline constexpr std::size_t kServiceFrameMaxChunkFragment = 32757;			//32767 - (2+1+2+4+1)

//経路別 frameBudget 推奨プロファイル (オンワイヤ物理フレーム長、length・CRC 込み)
inline constexpr std::size_t kServiceBudgetIpv6Min = 1152;					//IPv6 最小 MTU 1280B + 12B TS + SACK 余裕 (WSS/TLS1.3)
inline constexpr std::size_t kServiceBudgetEthernet = 1360;					//Ethernet 1500B IPv6 + 12B TS + PPPoE 余裕 (WSS/TLS1.3)
inline constexpr std::size_t kServiceBudgetTlsRecord = 16376;				//TLS 1.3 単一レコード (16384B - 8B WS C->S)
inline constexpr std::size_t kServiceBudgetTlsTwoRecords = 32760;			//TLS 1.3 2 レコード (32768B - 8B WS C->S)
inline constexpr std::size_t kServiceBudgetLocalMax = kServiceFrameMaxWireBytes;

//版の定数。片方の端だけが違う値を持つと、正しい相手を切ってしまうので、設定では変えられない。変えるときは版を上げる
inline constexpr std::size_t kServiceFrameMaxLogicalBody = 1048571;			//論理メッセージ 1 つの body (1 MiB - 5 B)
inline constexpr std::size_t kServiceFrameMinNonFinalFragment = 512;		//最後でないチャンクの fragment の最小
inline constexpr std::size_t kServiceFrameMaxChunks = 2048;					//論理メッセージ 1 つのチャンク数
inline constexpr std::size_t kServiceFrameMaxReassemblies = 8;				//片方向で同時に分割中の論理メッセージ。送信側が守り、受信側は 9 件目で切る
inline constexpr std::size_t kServiceFrameMaxReassemblyBytes = 8 * 1024 * 1024;	//片方向の再構築の合計
inline constexpr std::chrono::seconds kServiceFrameReassemblyIdle{ 10 };	//この間、続きのチャンクが届かなければ切る。全体の時間には期限が無い
inline constexpr std::size_t kServiceBudgetMin = kServiceFrameMinNonFinalFragment + 10;	//これより小さい frameBudget では、自分の分割が最小の fragment を割る
inline constexpr std::size_t kServiceRequestIdSoftLimit = 49152;			//使用中の requestId がここに達したら goaway を送る (75%)

static_assert(kServiceFrameMaxChunks * kServiceFrameMinNonFinalFragment >= kServiceFrameMaxLogicalBody);
static_assert(kServiceFrameMaxReassemblies * kServiceFrameMaxLogicalBody <= kServiceFrameMaxReassemblyBytes);

inline constexpr std::uint8_t kServiceFrameKindFlagChunk = 0x80;
inline constexpr std::uint8_t kServiceFrameKindFlagEndStream = 0x40;
inline constexpr std::uint8_t kServiceFrameKindMaskReserved = 0x30;
inline constexpr std::uint8_t kServiceFrameKindMaskBase = 0x0F;

enum class ServiceFrameKind : std::uint8_t {
	request = 1,
	response = 2,
	error = 3,
	ping = 4,
	pong = 5,
	push = 6,
	goaway = 7,
};

//双方向の接続で、届いたフレームを受け持つ側。requestId は要求を出した側ごとに別の番号で、両端が同じ値を使ってよい
//ping・pong は requestId とは独立した pingSeq 空間を使う
enum class ServiceFrameSide {
	callee,	//request。自分が呼ばれる側 (ChainHost)
	caller,	//response・error・push。自分が出した要求への答え (ChainInbox)
	link,	//ping・pong・goaway。接続そのもの
};
ServiceFrameSide service_frame_side(ServiceFrameKind kind);

struct ServiceFrame {
	ServiceFrameKind kind = ServiceFrameKind::ping;
	std::uint16_t request_id = 0;
	bool end_stream = false;
	bool chunked = false;
	std::uint16_t first_id = 0;	//chunked=true のとき、元の論理 requestId
	std::uint16_t next_id = 0;	//chunked=true のとき、次のチャンク ID (0 は最終)
	std::string body;			//chunked=true のときは fragment
};

//goaway の reasonCode。知らない値が来ても、同じに扱う
enum class ServiceGoawayReason : std::uint16_t {
	request_ids = 1,	//使用中の requestId が上限に近い
	shared_memory = 2,	//共有メモリの設定を変える
	planned_stop = 3,	//計画した停止
};

struct ServiceGoawayView {
	std::uint16_t last_accepted_id = 0;	//記録用。番号は巡回し、分割で受付の順も入れ替わるので、要求が受け付けられたかの判定に使わない
	std::uint16_t reason_code = 0;
};

//CRC-8/AUTOSAR (width=8, poly=0x2F, init=0xFF, refin=false, refout=false, xorout=0xFF, check("123456789")=0xDF)
[[nodiscard]] std::uint8_t crc8_autosar(std::string_view data) noexcept;

//CRC-32C / Castagnoli (poly=0x1EDC6F41, reflected 0x82F63B78, init=0xFFFFFFFF, xorout=0xFFFFFFFF, check("123456789")=0xE3069283)
//共有メモリのリングスロット外枠で使う。対応 CPU ではハードウェア命令を使う
[[nodiscard]] std::uint32_t crc32c_update(std::uint32_t crc, std::string_view data) noexcept;
[[nodiscard]] std::uint32_t crc32c(std::string_view data) noexcept;

//frameBudget (オンワイヤ最大バイト数、<= 32767) から 1 フレームに入る最大 body / fragment 長を返す (129B 空白を正しく扱う)
[[nodiscard]] std::size_t service_frame_max_normal_body(std::size_t frame_budget) noexcept;
[[nodiscard]] std::size_t service_frame_max_chunk_fragment(std::size_t frame_budget) noexcept;

enum class ServiceFramePeekStatus : std::uint8_t {
	incomplete,
	ok,
	invalid,
};

struct ServiceFramePeek {
	ServiceFramePeekStatus status = ServiceFramePeekStatus::incomplete;
	std::size_t wire_bytes = 0;	//status == ok のとき、length プレフィックスを含む物理フレーム全体のバイト数
};

//先頭 1〜2 バイトから物理フレーム全体のバイト数だけを検証して返す (WebSocket の 1 メッセージ = 1 フレーム検証用)
[[nodiscard]] ServiceFramePeek peek_service_frame_wire_size(std::string_view bytes,
	std::size_t max_wire_bytes = kServiceFrameMaxWireBytes) noexcept;

//非チャンクの物理フレームを 1 つ作る。種別制約 (requestId・END_STREAM・最小/最大長) に反する場合は空
[[nodiscard]] std::optional<std::string> encode_service_frame(ServiceFrameKind kind, std::uint16_t request_id,
	std::string_view body, bool end_stream = true);

//チャンク物理フレームを 1 つ作る。1 チャンク完結・空チャンク・自己リンク・上限超過は空
[[nodiscard]] std::optional<std::string> encode_service_chunk(ServiceFrameKind base_kind, std::uint16_t request_id,
	std::uint16_t first_id, std::uint16_t next_id, std::string_view fragment, bool end_stream);

//論理メッセージ 1 つを frame_budget 以下の 1 枚以上の物理フレーム列に符号化する
//frame_budget 内に収まる場合は非チャンク 1 枚、超える場合はローカル局所 nextId でチャンク分割する
//frame_budget が kServiceBudgetMin 未満なら、分割が要らなくても空 (大きいメッセージだけが相手に切られる設定を、始めから断る)
//同時に分割中の数は数えない。同じ接続で kServiceFrameMaxReassemblies 件を超えて混ぜないのは、送る側の役目
[[nodiscard]] std::optional<std::vector<std::string>> encode_service_message(ServiceFrameKind kind,
	std::uint16_t request_id, std::string_view body, bool end_stream,
	std::size_t frame_budget = kServiceFrameMaxWireBytes);

[[nodiscard]] std::string encode_service_goaway(const ServiceGoawayView& goaway);
[[nodiscard]] std::optional<ServiceGoawayView> decode_service_goaway(std::string_view body) noexcept;

//受け取ったバイト列を順に渡すと、揃った物理フレームを取り出せる。failed になったら接続を切る (それ以後は何も返さない)
//  非正規 var15・範囲外の length・未知の kind・予約 bit 非 0・END_STREAM 違反・不正な requestId は body を待たずに failed になる
//  末尾の CRC-8/AUTOSAR 不一致も failed になる
class ServiceFrameReader {
public:
	explicit ServiceFrameReader(std::size_t max_wire_bytes = kServiceFrameMaxWireBytes)
		: max_wire_bytes_(max_wire_bytes > kServiceFrameMaxWireBytes ? kServiceFrameMaxWireBytes : max_wire_bytes) {}

	void append(std::string_view chunk) noexcept;
	[[nodiscard]] std::optional<ServiceFrame> next() noexcept;
	[[nodiscard]] bool failed() const noexcept { return failed_; }
	[[nodiscard]] std::size_t buffered() const noexcept { return buffer_.size() - position_; }

private:
	std::size_t max_wire_bytes_;
	std::string buffer_;
	std::size_t position_ = 0;	//取り出し済みの長さ
	bool failed_ = false;
};

//物理フレーム列を論理メッセージへ再構築する。再構築・順序排他キーは (dirBit, firstId)
//  dirBit=0: request、dirBit=1: response/error/push。同一キーで進行中のチャンクがある間の割込 (非チャンク含む) はプロトコルエラー
class ServiceFrameReassembler {
public:
	using Clock = std::chrono::steady_clock;

	//物理フレームを 1 枚受け取り、論理メッセージが完成したら返す。プロトコル違反なら failed() が true になる
	[[nodiscard]] std::optional<ServiceFrame> push(ServiceFrame&& frame, Clock::time_point now = Clock::now());
	//続きのチャンクが kServiceFrameReassemblyIdle を超えて届かないものがあれば、failed() を true にして false を返す
	//  active_count() が 0 でない間は、数秒おきに呼ぶ。届かなくなった相手は、push では見つけられない
	[[nodiscard]] bool check_timeouts(Clock::time_point now = Clock::now()) noexcept;
	//切断・再接続時に未完チャンクをすべて破棄する
	void reset() noexcept;

	//その番号の再構築が途中か。向きは kind で見分ける (response・error・push は同じ)。途中の番号は使い回さない
	[[nodiscard]] bool assembling(ServiceFrameKind kind, std::uint16_t first_id) const noexcept { return active_.contains(make_key(kind, first_id)); }

	[[nodiscard]] bool failed() const noexcept { return failed_; }
	[[nodiscard]] std::size_t active_count() const noexcept { return active_.size(); }
	[[nodiscard]] std::size_t buffered_bytes() const noexcept { return total_bytes_; }

private:
	struct Entry {
		ServiceFrameKind base_kind = ServiceFrameKind::request;
		bool end_stream = false;
		std::uint16_t expected_next_id = 0;
		std::size_t chunks = 0;
		Clock::time_point last_chunk_at{};
		std::unordered_set<std::uint16_t> seen_ids;
		std::string body;
	};

	static std::uint32_t make_key(ServiceFrameKind kind, std::uint16_t first_id) noexcept {
		const std::uint32_t dir_bit = kind == ServiceFrameKind::request ? 0u : 1u;
		return (dir_bit << 16) | first_id;
	}

	std::unordered_map<std::uint32_t, Entry> active_;
	std::size_t total_bytes_ = 0;
	bool failed_ = false;
};

//request の body。中身は解析に使ったバイト列を借りる
struct ServiceRequestView {
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 0;
	std::string_view service_auth;	//秘匿値。ログに出さない
	std::string_view subject_auth;	//秘匿値。ログに出さない。利用者のいない要求では空
	std::string_view params;		//CBOR。service_auth と subject_auth の検証が済むまで解釈しない
};

//固定長の部分が収まらない、または長さの field が残りを超えるなら空 (TRANSPORT_MALFORMED)
std::optional<ServiceRequestView> decode_service_request(std::string_view body) noexcept;
//資格情報が 65535 バイトを超えるなら空
std::optional<std::string> encode_service_request(const ServiceRequestView& request);

//error の body。message と diagnostics は解析に使ったバイト列を借りる
struct ServiceErrorView {
	std::uint16_t code = 0;
	bool retryable = false;
	std::string_view message;		//人が読む説明 (UTF-8)。処理の分岐に使わない
	std::string_view diagnostics;	//CBOR の配列
};

//配置に合わない、または message が UTF-8 でないなら空 (client は接続を切る)
std::optional<ServiceErrorView> decode_service_error(std::string_view body) noexcept;
//message は UTF-8 の文字の切れ目で 1024 バイトまでに切り詰める。diagnostics が空なら空の配列を入れる
std::string encode_service_error(const ServiceErrorView& error);

}
