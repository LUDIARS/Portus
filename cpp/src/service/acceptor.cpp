// Domain: service-connection
#include "acceptor.hpp"

#include <utility>

namespace portus {

namespace {

constexpr int kRetryMs = 100;

}

ServiceAcceptor::ServiceAcceptor(EventLoop& loop, Listener listener, std::function<void(socket_t fd)> accepted)
	: loop_(loop)
	, listener_(listener)
	, accepted_(std::move(accepted)) {}

ServiceAcceptor::~ServiceAcceptor() {
	if (listener_.fd != kInvalidSocket) close_socket(listener_.fd);
}

void ServiceAcceptor::start() {
	const std::weak_ptr<ServiceAcceptor> weak = weak_from_this();
	loop_.add(listener_.fd, kRead, [weak](unsigned) {
		if (const auto self = weak.lock()) self->on_ready();
	});
}

void ServiceAcceptor::stop() {
	if (retry_timer_ != 0) loop_.cancel_timer(retry_timer_);
	retry_timer_ = 0;
	if (listener_.fd == kInvalidSocket) return;
	loop_.remove(listener_.fd);
	close_socket(std::exchange(listener_.fd, kInvalidSocket));
}

void ServiceAcceptor::on_ready() {
	while (listener_.fd != kInvalidSocket) {
		const socket_t fd = accept_tcp(listener_.fd, nullptr);
		if (fd != kInvalidSocket) {
			accepted_(fd);
			continue;
		}
		if (last_error_would_block()) return;
		//fd の上限など。待ち受けたままだと poll がすぐ戻り続けるので、少し外してから戻す
		loop_.remove(listener_.fd);
		const std::weak_ptr<ServiceAcceptor> weak = weak_from_this();
		retry_timer_ = loop_.set_timer(kRetryMs, [weak] {
			const auto self = weak.lock();
			if (!self || self->listener_.fd == kInvalidSocket) return;
			self->retry_timer_ = 0;
			self->start();
		});
		return;
	}
}

}
