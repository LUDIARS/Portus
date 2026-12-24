// Domain: service-connection
#pragma once
//待ち受け 1 つ (src 内部専用)。受けた接続を渡すだけで、数は見ない
//Thread-safety: loop-thread-only
#include <functional>
#include <memory>
#include <string>

#include "portus/event_loop.hpp"

namespace portus {

class ServiceAcceptor : public std::enable_shared_from_this<ServiceAcceptor> {
public:
	ServiceAcceptor(EventLoop& loop, Listener listener, std::function<void(socket_t fd)> accepted);
	~ServiceAcceptor();
	ServiceAcceptor(const ServiceAcceptor&) = delete;
	ServiceAcceptor& operator=(const ServiceAcceptor&) = delete;

	void start();
	void stop();

private:
	void on_ready();

	EventLoop& loop_;
	Listener listener_;
	std::function<void(socket_t fd)> accepted_;
	std::uint64_t retry_timer_ = 0;
};

}
