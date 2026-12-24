// Domain: service-connection
#pragma once
//ServiceServer の中身 (src 内部専用)
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "acceptor.hpp"
#include "link.hpp"
#include "portus/service_server.hpp"
#include "portus/thread_pool.hpp"

namespace portus {

//Thread-safety: loop-thread-only (stopping と 2 つのプールの submit を除く)
struct ServiceServer::Core : std::enable_shared_from_this<ServiceServer::Core> {
	//受け取ってから、番号を使い終わるまでの要求
	struct Request {
		std::uint64_t ticket = 0;	//番号は使い回されるので、検証の結果はこれで対応付ける
		std::uint64_t timer = 0;	//検証の時間切れ
		std::size_t bytes = 0;		//まだ答えていない間だけ数える
		bool answered = false;
	};
	struct Connection {
		std::shared_ptr<ServiceLink> link;
		std::map<std::uint32_t, Request> requests;
		std::size_t unanswered = 0;
	};
	struct Admission;	//検証の結果

	EventLoop& loop;
	ServiceServerOptions options;
	ServiceAuthenticator authenticate;
	std::map<std::uint16_t, ServiceRoute> routes;
	std::map<std::uint64_t, Connection> connections;
	std::shared_ptr<ServiceAcceptor> acceptor;
	std::function<void(std::uint64_t)> disconnected;
	std::function<void(std::uint64_t)> drained;
	std::uint64_t next_connection = 1;
	std::uint64_t next_ticket = 1;
	std::size_t unanswered_bytes = 0;
	std::atomic<bool> stopping{ false };	//積まれたままの検証と操作を、動かさずに捨てる
	std::unique_ptr<ThreadPool> auth_pool;
	std::unique_ptr<ThreadPool> workers;

	Core(EventLoop& loop, ServiceServerOptions options, ServiceAuthenticator authenticate);

	//server.cpp
	void accept(socket_t fd);
	void on_closed(std::uint64_t connection, const std::string& reason);
	void shutdown();
	Request* find(std::uint64_t connection, std::uint32_t request_id);
	void settle(Connection& connection, Request& request);
	void reply(std::uint64_t connection, std::uint32_t request_id, ServiceFrameKind kind, std::string_view body, bool last);
	void fail(std::uint64_t connection, std::uint32_t request_id, const ServiceFailure& failure);

	//server_request.cpp
	void on_frame(std::uint64_t connection, ServiceFrame frame);
	void on_request(std::uint64_t connection, ServiceFrame frame);
	void start_verification(std::uint64_t connection, std::uint32_t request_id, const ServiceRoute& route, std::string body);
	Admission verify(const ServiceRoute& route, const TlsPeer& peer, const std::string& body) const;
	void admit(std::uint64_t connection, std::uint32_t request_id, std::uint64_t ticket, const ServiceRoute& route, Admission admission);
	void run_operation(const std::shared_ptr<const ServiceOperation>& operation, ServiceRequest request);
	ServiceAnswer handle(const ServiceOperation& operation, const ServiceRequest& request) const;
	void answer(std::uint64_t connection, std::uint32_t request_id, const ServiceErrorCodes& errors, const ServiceAnswer& answer);
};

}
