// Domain: external-clients
#pragma once
//1 本の接続 (平文または TLS) を、全体の期限と取り消しの印の付きで読み書きする (src 内部専用)
//Thread-safety: thread-compatible (cancel の指す先だけは、ほかのスレッドから立ててよい)
#include <atomic>
#include <chrono>
#include <cstddef>
#include <string>

#include "portus/socket.hpp"

namespace portus {

class Channel {
public:
	using Deadline = std::chrono::steady_clock::time_point;

	//接続する。tls なら証明書とホスト名を検証してハンドシェイクまで終える。失敗は FetchError、取り消しは FetchCancelled
	//  cancel は null 可。指す先は Channel より長く生きること (fetch では FetchRequest::cancel が持つ)
	Channel(const std::string& host, int port, bool tls, const std::string& ca_file, Deadline deadline, const std::atomic<bool>* cancel);
	~Channel();
	Channel(const Channel&) = delete;
	Channel& operator=(const Channel&) = delete;

	void write_all(const std::string& data);
	std::size_t read(char* buf, std::size_t len);	//0 = 相手が正常に閉じた

private:
	void wait(unsigned interest);
	void release();	//ssl_ とソケットを手放す

	socket_t fd_ = kInvalidSocket;
	void* ssl_ = nullptr;
	Deadline deadline_;
	const std::atomic<bool>* cancel_;
};

}
