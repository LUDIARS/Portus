// Domain: service-connection
#pragma once
//相互認証の TLS 1 本の上のフレームの読み書き (src 内部専用。呼ぶ側と呼ばれる側が共に使う)
//  ハンドシェイクの時間切れ、ping と pong、送信待ちの上限をここで済ませ、残りのフレームだけを渡す
//  フレームの違反・切断・pong の無応答で閉じ、closed を 1 回だけ呼ぶ
//Thread-safety: loop-thread-only。コールバックもループスレッドで呼ぶ。その中で send・close してよい
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "portus/service_types.hpp"
#include "portus/tcp_conn.hpp"

namespace portus {

class TlsMutualContext;

class ServiceLink : public std::enable_shared_from_this<ServiceLink> {
public:
	struct Events {
		std::function<void()> opened;	//相手を確かめた
		std::function<void(ServiceFrame frame)> frame;	//ping と pong は渡さない
		std::function<void()> drained;	//送信待ちがはけた
		std::function<void(const std::string& reason)> closed;	//理由に、相手が送った値は入れない
	};

	//fd は接続済みのソケット。以後はこの型が持つ
	ServiceLink(EventLoop& loop, socket_t fd, const ServiceLinkOptions& options);

	//準備できなければ偽 (閉じてある。closed は呼ばない)
	[[nodiscard]] bool start(const std::shared_ptr<const TlsMutualContext>& tls, Events events);
	void send(ServiceFrameKind kind, std::uint32_t request_id, std::string_view body);
	void close(const std::string& reason);

	bool open() const { return open_; }
	bool closed() const { return closed_; }
	bool congested() const { return conn_->buffered() > options_.high_water; }
	const TlsPeer& peer() const { return conn_->tls_peer(); }

private:
	using Clock = std::chrono::steady_clock;

	void on_secure();
	void on_drained();
	void on_data(std::string_view data);
	void on_frame(ServiceFrame frame);
	void on_closed();
	void set_timer(int delay_ms, void (ServiceLink::*task)());
	void stop_timer();
	void check_alive();
	void on_pong_timeout();
	void on_handshake_timeout();

	EventLoop& loop_;
	ServiceLinkOptions options_;
	std::shared_ptr<TcpConn> conn_;
	ServiceFrameReader reader_;
	Events events_;
	std::string reason_;
	Clock::time_point last_frame_{};
	std::uint64_t timer_ = 0;
	std::uint32_t ping_id_ = 0;
	bool waiting_pong_ = false;
	bool open_ = false;
	bool closed_ = false;
};

}
