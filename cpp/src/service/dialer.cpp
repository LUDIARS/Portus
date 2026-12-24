// Domain: service-connection
#include "dialer.hpp"

#include <exception>
#include <utility>

namespace portus {

ServiceDialer::ServiceDialer(EventLoop& loop, std::string host, int port, int timeout_ms, Done done)
	: loop_(loop)
	, host_(std::move(host))
	, port_(port)
	, timeout_ms_(timeout_ms)
	, done_(std::move(done)) {}

ServiceDialer::~ServiceDialer() {
	if (fd_ != kInvalidSocket) close_socket(fd_);
}

void ServiceDialer::start(ThreadPool& pool) {
	const std::weak_ptr<ServiceDialer> weak = weak_from_this();
	const bool queued = pool.submit([weak, &loop = loop_, host = host_, port = port_] {
		std::vector<SockAddr> addresses;
		std::string problem;
		try {
			addresses = resolve_tcp(host, port);
		} catch (const std::exception& error) {
			problem = error.what();
		}
		loop.post([weak, addresses = std::move(addresses), problem = std::move(problem)] {
			if (const auto self = weak.lock()) self->on_resolved(addresses, problem);
		});
	});
	if (queued) return;
	loop_.post([weak] {
		if (const auto self = weak.lock()) self->finish(kInvalidSocket, "too busy to resolve the host");
	});
}

void ServiceDialer::cancel() {
	done_ = nullptr;
	finish(kInvalidSocket, {});
}

void ServiceDialer::on_resolved(std::vector<SockAddr> addresses, const std::string& problem) {
	if (!done_) return;
	if (!problem.empty()) return finish(kInvalidSocket, problem);
	addresses_ = std::move(addresses);
	const std::weak_ptr<ServiceDialer> weak = weak_from_this();
	timer_ = loop_.set_timer(timeout_ms_, [weak] {
		const auto self = weak.lock();
		if (!self) return;
		self->timer_ = 0;
		self->finish(kInvalidSocket, "connect timeout");
	});
	try_next();
}

void ServiceDialer::try_next() {
	while (next_ < addresses_.size()) {
		bool in_progress = false;
		fd_ = start_connect(addresses_[next_++], &in_progress);
		if (fd_ == kInvalidSocket) continue;
		if (!in_progress) return finish(std::exchange(fd_, kInvalidSocket), {});
		const std::weak_ptr<ServiceDialer> weak = weak_from_this();
		loop_.add(fd_, kWrite, [weak](unsigned) {
			if (const auto self = weak.lock()) self->on_writable();
		});
		return;
	}
	finish(kInvalidSocket, "cannot connect");
}

void ServiceDialer::on_writable() {
	if (socket_error(fd_) != 0) {
		drop_socket();
		return try_next();
	}
	loop_.remove(fd_);
	finish(std::exchange(fd_, kInvalidSocket), {});
}

void ServiceDialer::drop_socket() {
	if (fd_ == kInvalidSocket) return;
	loop_.remove(fd_);
	close_socket(std::exchange(fd_, kInvalidSocket));
}

void ServiceDialer::finish(socket_t fd, const std::string& reason) {
	drop_socket();
	if (timer_ != 0) loop_.cancel_timer(timer_);
	timer_ = 0;
	const Done done = std::exchange(done_, nullptr);
	if (done) done(fd, reason);
}

}
