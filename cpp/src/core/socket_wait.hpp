// Domain: foundation-runtime
#pragma once
//1 本のソケットを待ち、poll の失敗を期限切れと分けて返す (src 内部専用)
//  公開の wait_socket は両方を 0 で返す。待ちを区切って繰り返す呼び出し側 (取り消しの印付きの fetch) は、
//  0 を「区切りが尽きた」と読んで待ち直すので、poll が失敗し続けると期限まで空回りする。それを避けるためにこちらを使う
#include "portus/socket.hpp"

namespace portus {

enum class SocketWaitStatus {
	Ready,	//events に事象がある
	Idle,	//timeout_ms までに事象が無かった、またはシグナルで早く戻った (POSIX の EINTR)。残り時間を測り直して待ち直してよい
	Failed,	//poll 自体が失敗した (WSAENETDOWN・WSAENOBUFS・ENOMEM など)。待ち直しても直らない
};

struct SocketWaitResult {
	SocketWaitStatus status = SocketWaitStatus::Idle;
	unsigned events = 0;	//Ready のときだけ 0 以外 (kRead / kWrite / kError のビット。wait_socket と同じ)
};

SocketWaitResult wait_socket_status(socket_t fd, unsigned interest, int timeout_ms);

}
