// Domain: service-chain
#pragma once
//サービス間 transport のフレーム (AIFormat protocol/service-transport.md)。入出力を持たず、バイト列だけを扱う
//  length:u32 | kind:u8 | requestId:u32 | body。数値は符号なしの big-endian
//  body のうち、認証の前に読むのは固定長の数値と長さ付きの bytes 列だけ。params と diagnostics は CBOR のまま渡し、ここでは解釈しない
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace portus {

inline constexpr std::string_view kServiceAlpn = "ludiars-service/3";	//両端が要求を出せる版。1 と 2 とはつながらない
inline constexpr std::size_t kServiceFrameMinLength = 5;					//kind と requestId の分
inline constexpr std::size_t kServiceFrameHeaderBytes = 4 + kServiceFrameMinLength;
inline constexpr std::size_t kServiceFrameDefaultMaxLength = 1024 * 1024;	//length の上限の既定

enum class ServiceFrameKind : std::uint8_t {
	request = 1,
	response = 2,
	error = 3,
	ping = 4,
	pong = 5,
	push = 6,
};

//双方向の接続で、届いたフレームを受け持つ側。requestId は要求を出した側ごとに別の番号で、両端が同じ値を使ってよい
enum class ServiceFrameSide {
	callee,	//request。自分が呼ばれる側 (ChainHost)
	caller,	//response・error・push。自分が出した要求への答え (ChainInbox)
	link,	//ping・pong。接続そのもの
};
ServiceFrameSide service_frame_side(ServiceFrameKind kind);

struct ServiceFrame {
	ServiceFrameKind kind = ServiceFrameKind::ping;
	std::uint32_t request_id = 0;
	std::string body;
};

//body が length に収まらない (4GiB 近い) ときは空
std::optional<std::string> encode_service_frame(ServiceFrameKind kind, std::uint32_t request_id, std::string_view body);

//受け取ったバイト列を順に渡すと、揃ったフレームを取り出せる。failed になったら接続を切る (それ以後は何も返さない)
//  length が範囲の外・未知の kind は、body を待たずに failed になる。溜めるのは揃っていないフレーム 1 つと、渡されたひと塊まで
class ServiceFrameReader {
public:
	explicit ServiceFrameReader(std::size_t max_length = kServiceFrameDefaultMaxLength) : max_length_(max_length) {}

	void append(std::string_view chunk) noexcept;
	std::optional<ServiceFrame> next() noexcept;
	bool failed() const { return failed_; }
	std::size_t buffered() const { return buffer_.size() - position_; }

private:
	std::size_t max_length_;
	std::string buffer_;
	std::size_t position_ = 0;	//取り出し済みの長さ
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
