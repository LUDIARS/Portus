// Domain: foundation-runtime
#pragma once
//OS で書き方が変わるソケットの処理 (src 内部専用)。実装は socket_win.cpp / socket_posix.cpp で、CMake がどちらかを選ぶ
//  公開の close_socket・set_nonblocking・set_nodelay・shutdown_write・last_error_would_block・socket_recv・socket_send・make_wake_pair も同じ 2 つにある
#include "platform.hpp"

namespace portus::detail {

void start_network();	//プロセスで 1 回だけ net_init から呼ぶ。失敗は std::runtime_error
int last_socket_error();
bool last_connect_in_progress();	//非ブロッキングの connect が進行中か (失敗ではない)
bool last_wait_interrupted();	//poll がシグナルで早く戻ったか (失敗ではなく、待ち直せばよい)
void claim_listen_address(native_t fd);	//bind の前に、待ち受けるアドレスの取り方を決める

}
