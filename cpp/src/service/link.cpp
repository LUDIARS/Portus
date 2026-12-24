// Domain: service-connection
#include "link.hpp"

#include <optional>
#include <stdexcept>
#include <utility>

#include "portus/tls_mutual.hpp"

namespace portus {

ServiceLink::ServiceLink(EventLoop& loop, socket_t fd, const ServiceLinkOptions& options)
	: loop_(loop)
	, options_(options)
	, conn_(std::make_shared<TcpConn>(loop, fd, options.max_buffered))
	, reader_(options.max_frame_length) {}

bool ServiceLink::start(const std::shared_ptr<const TlsMutualContext>& tls, Events events) {
	try {
		conn_->enable_tls_mutual(tls);
	} catch (const std::runtime_error&) {
		closed_ = true;
		conn_->close();
		return false;
	}
	events_ = std::move(events);
	//conn_ は this が持つ。this への参照は、閉じたときに TcpConn が手放す
	const std::shared_ptr<ServiceLink> self = shared_from_this();
	conn_->set_on_secure([self] { self->on_secure(); });
	conn_->set_on_data([self](const char* data, std::size_t size) { self->on_data(std::string_view(data, size)); });
	conn_->set_on_drain([self] { self->on_drained(); });
	conn_->set_on_close([self] { self->on_closed(); });
	set_timer(options_.handshake_timeout_ms, &ServiceLink::on_handshake_timeout);
	conn_->start();
	return true;
}

void ServiceLink::send(ServiceFrameKind kind, std::uint32_t request_id, std::string_view body) {
	if (closed_) return;
	const auto bytes = encode_service_frame(kind, request_id, body);
	if (!bytes) return close("frame too large to send");
	const bool waiting = conn_->buffered() > 0;
	conn_->write(*bytes);
	//溜まっていた分を write の中で送り切ると、TcpConn は知らせない
	if (!waiting || closed_ || conn_->buffered() > 0) return;
	const std::weak_ptr<ServiceLink> weak = weak_from_this();
	loop_.post([weak] {
		if (const auto self = weak.lock()) self->on_drained();
	});
}

void ServiceLink::close(const std::string& reason) {
	if (closed_) return;
	reason_ = reason;
	conn_->close();
}

void ServiceLink::on_closed() {
	if (closed_) return;
	closed_ = true;
	open_ = false;
	stop_timer();
	if (reason_.empty()) reason_ = conn_->tls_failure();
	if (reason_.empty()) reason_ = "connection closed";
	//コールバックが持つ参照を、ここで手放す
	const Events events = std::exchange(events_, Events{});
	if (events.closed) events.closed(reason_);
}

void ServiceLink::on_secure() {
	open_ = true;
	last_frame_ = Clock::now();
	set_timer(options_.ping_interval_ms, &ServiceLink::check_alive);
	if (const auto opened = events_.opened) opened();
}

void ServiceLink::on_drained() {
	if (!open_) return;
	if (const auto drained = events_.drained) drained();
}

void ServiceLink::on_data(std::string_view data) {
	reader_.append(data);
	while (!closed_) {
		std::optional<ServiceFrame> frame = reader_.next();
		if (!frame) break;
		last_frame_ = Clock::now();
		on_frame(std::move(*frame));
	}
	if (!closed_ && reader_.failed()) close("invalid frame");
}

void ServiceLink::on_frame(ServiceFrame frame) {
	const bool probe = frame.kind == ServiceFrameKind::ping || frame.kind == ServiceFrameKind::pong;
	if (!probe) {
		if (const auto deliver = events_.frame) deliver(std::move(frame));
		return;
	}
	if (!frame.body.empty()) return close("ping or pong with a body");
	if (frame.kind == ServiceFrameKind::ping) return send(ServiceFrameKind::pong, frame.request_id, {});
	if (!waiting_pong_ || frame.request_id != ping_id_) return;	//遅れて届いた、前の ping への答え
	waiting_pong_ = false;
	set_timer(options_.ping_interval_ms, &ServiceLink::check_alive);
}

void ServiceLink::set_timer(int delay_ms, void (ServiceLink::*task)()) {
	stop_timer();
	const std::weak_ptr<ServiceLink> weak = weak_from_this();
	timer_ = loop_.set_timer(delay_ms, [weak, task] {
		const auto self = weak.lock();
		if (!self) return;
		self->timer_ = 0;
		((*self).*task)();
	});
}

void ServiceLink::stop_timer() {
	if (timer_ != 0) loop_.cancel_timer(timer_);
	timer_ = 0;
}

//最後のフレームから間隔が空いていれば ping を送り、まだなら残りを待つ
void ServiceLink::check_alive() {
	const auto quiet = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - last_frame_).count();
	if (quiet < options_.ping_interval_ms) return set_timer(options_.ping_interval_ms - static_cast<int>(quiet), &ServiceLink::check_alive);
	waiting_pong_ = true;
	set_timer(options_.pong_timeout_ms, &ServiceLink::on_pong_timeout);
	send(ServiceFrameKind::ping, ++ping_id_, {});
}

void ServiceLink::on_pong_timeout() {
	close("no pong");
}

void ServiceLink::on_handshake_timeout() {
	close("handshake timeout");
}

}
