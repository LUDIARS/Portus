// Domain: external-clients
#pragma once
//外向き通信の待ちを、全体の期限と取り消しの印の両方で打ち切る (src 内部専用)
//  Channel (fetch の接続) が使う。待ちを kFetchCancelCheckMs に区切って印を見るので、別スレッドから立てた印に気付ける
#include <atomic>
#include <chrono>
#include <string>

#include "portus/socket.hpp"

namespace portus {

using FetchDeadline = std::chrono::steady_clock::time_point;

//cancel が立っていれば FetchCancelled。cancel が null なら何もしない
void throw_if_cancelled(const std::atomic<bool>* cancel);

//fd に interest の事象が来るまで待つ。期限切れは FetchError("timeout")、取り消しは FetchCancelled
void wait_socket_until(socket_t fd, unsigned interest, FetchDeadline deadline, const std::atomic<bool>* cancel);

//host:port へ TCP で繋ぐ。解決した候補を順に試す (connect_tcp と同じ順序と失敗の扱い)。
//  名前解決の失敗・どの候補にも繋がらない (期限切れを含む) は FetchError、取り消しは FetchCancelled
socket_t connect_until(const std::string& host, int port, FetchDeadline deadline, const std::atomic<bool>* cancel);

}
