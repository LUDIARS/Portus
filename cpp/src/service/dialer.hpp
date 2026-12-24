// Domain: service-connection
#pragma once
//TCP の接続を 1 回試す (src 内部専用)。名前解決は worker スレッドで、残りはループスレッドで進める
//Thread-safety: loop-thread-only
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "portus/event_loop.hpp"
#include "portus/thread_pool.hpp"

namespace portus {

class ServiceDialer : public std::enable_shared_from_this<ServiceDialer> {
public:
	//つながれば fd (受け取った側が閉じる)、だめなら kInvalidSocket と理由。1 回だけ呼ぶ
	using Done = std::function<void(socket_t fd, const std::string& reason)>;

	ServiceDialer(EventLoop& loop, std::string host, int port, int timeout_ms, Done done);
	~ServiceDialer();
	ServiceDialer(const ServiceDialer&) = delete;
	ServiceDialer& operator=(const ServiceDialer&) = delete;

	void start(ThreadPool& pool);
	void cancel();	//done を呼ばずにやめる

private:
	void on_resolved(std::vector<SockAddr> addresses, const std::string& problem);
	void try_next();
	void on_writable();
	void finish(socket_t fd, const std::string& reason);
	void drop_socket();

	EventLoop& loop_;
	std::string host_;
	int port_;
	int timeout_ms_;
	Done done_;
	std::vector<SockAddr> addresses_;
	std::size_t next_ = 0;
	socket_t fd_ = kInvalidSocket;
	std::uint64_t timer_ = 0;
};

}
