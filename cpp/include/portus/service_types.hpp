// Domain: service-connection
#pragma once
//サービス間の接続 (AIFormat protocol/service-transport.md) で、呼ぶ側と呼ばれる側が共に使う型
#include <cstddef>
#include <cstdint>
#include <string>

#include "portus/json.hpp"
#include "portus/service_frame.hpp"

namespace portus {

//どの契約でも使う error の番号。要求を受け取れなかったことを示す
inline constexpr std::uint16_t kTransportMalformed = 0x0001;
inline constexpr std::uint16_t kTransportOperationUnknown = 0x0002;

//接続 1 本の設定。両端で同じでなくてよい
struct ServiceLinkOptions {
	std::size_t max_frame_length = kServiceFrameDefaultMaxLength;	//受け取るフレームの length の上限
	std::size_t high_water = 4 * 1024 * 1024;	//送信待ちがこれを超えたら、はけるまで push を止める
	std::size_t max_buffered = 64 * 1024 * 1024;	//送信待ちがこれを超えた接続は切る
	int handshake_timeout_ms = 5000;
	int ping_interval_ms = 30000;	//最後にフレームを受け取ってから、生存を確かめるまで
	int pong_timeout_ms = 10000;	//答えが無ければ切る
};

//error フレームの中身
struct ServiceFailure {
	std::uint16_t code = 0;
	bool retryable = false;		//要求を変えずに、時間を置いて出し直せば成功しうる
	std::string message;		//人が読む説明。処理の分岐に使わない
	Json diagnostics = Json::array();
	bool operator==(const ServiceFailure&) const = default;
};

}
