// Domain: service-connection
//待ち受け、接続、答えの送り出し
#include <algorithm>
#include <utility>

#include "portus/cbor.hpp"
#include "server_core.hpp"

namespace portus {

ServiceServer::Core::Core(EventLoop& loop, ServiceServerOptions options, ServiceAuthenticator authenticate)
	: loop(loop)
	, options(std::move(options))
	, authenticate(std::move(authenticate))
	, auth_pool(std::make_unique<ThreadPool>(this->options.auth_threads))
	, workers(std::make_unique<ThreadPool>(this->options.worker_threads)) {}

void ServiceServer::Core::accept(socket_t fd) {
	if (connections.size() >= options.max_connections) {
		options.log.warn("service connection refused: too many connections");
		return close_socket(fd);
	}
	const std::uint64_t id = next_connection++;
	const auto link = std::make_shared<ServiceLink>(loop, fd, options.link);
	connections[id].link = link;
	const std::weak_ptr<Core> weak = weak_from_this();
	const bool started = link->start(options.tls, ServiceLink::Events{
		.opened = [weak, id] {
			const auto self = weak.lock();
			if (self) self->options.log.debug("service connected", Json::object({ { "connection", id }, { "peer", self->connections.at(id).link->peer().name } }));
		},
		.frame = [weak, id](ServiceFrame frame) {
			if (const auto self = weak.lock()) self->on_frame(id, std::move(frame));
		},
		.drained = [weak, id] {
			const auto self = weak.lock();
			if (self && self->drained) self->drained(id);
		},
		.closed = [weak, id](const std::string& reason) {
			if (const auto self = weak.lock()) self->on_closed(id, reason);
		},
	});
	if (!started) connections.erase(id);
}

void ServiceServer::Core::on_closed(std::uint64_t connection, const std::string& reason) {
	const auto found = connections.find(connection);
	if (found == connections.end()) return;
	options.log.info("service disconnected", Json::object({ { "connection", connection }, { "peer", found->second.link->peer().name }, { "reason", reason } }));
	for (auto& [id, request] : found->second.requests) settle(found->second, request);
	connections.erase(found);
	if (disconnected) disconnected(connection);
}

void ServiceServer::Core::shutdown() {
	if (acceptor) acceptor->stop();
	acceptor.reset();
	std::vector<std::shared_ptr<ServiceLink>> links;
	for (const auto& [id, connection] : connections) links.push_back(connection.link);
	for (const auto& link : links) link->close("server closed");
}

ServiceServer::Core::Request* ServiceServer::Core::find(std::uint64_t connection, std::uint32_t request_id) {
	const auto at = connections.find(connection);
	if (at == connections.end()) return nullptr;
	const auto found = at->second.requests.find(request_id);
	return found == at->second.requests.end() ? nullptr : &found->second;
}

//答えたか、答えられなくなった。数えていた分を戻す
void ServiceServer::Core::settle(Connection& connection, Request& request) {
	if (request.answered) return;
	request.answered = true;
	if (request.timer != 0) loop.cancel_timer(request.timer);
	request.timer = 0;
	unanswered_bytes -= request.bytes;
	--connection.unanswered;
}

void ServiceServer::Core::reply(std::uint64_t connection, std::uint32_t request_id, ServiceFrameKind kind, std::string_view body, bool last) {
	Request* request = find(connection, request_id);
	if (!request) return;
	Connection& at = connections.at(connection);
	settle(at, *request);
	if (last) at.requests.erase(request_id);
	const auto link = at.link;	//送る途中で切れると at は消える
	link->send(kind, request_id, body);
}

void ServiceServer::Core::fail(std::uint64_t connection, std::uint32_t request_id, const ServiceFailure& failure) {
	const auto diagnostics = cbor_encode(failure.diagnostics);
	const std::string empty;
	reply(connection, request_id, ServiceFrameKind::error,
		encode_service_error({ failure.code, failure.retryable, failure.message, diagnostics.bytes ? *diagnostics.bytes : empty }), true);
}

ServiceServer::ServiceServer(std::shared_ptr<Core> core) : core_(std::move(core)) {}

ServiceServer::~ServiceServer() {
	close();
}

ServiceServer::Created ServiceServer::create(EventLoop& loop, ServiceServerOptions options, ServiceAuthenticator authenticate) {
	const ServiceLinkOptions& link = options.link;
	if (!options.tls || options.tls->role() != TlsRole::server) return { nullptr, "tls must be a server context" };
	if (!authenticate) return { nullptr, "authenticate is required" };
	if (options.auth_threads == 0 || options.worker_threads == 0) return { nullptr, "auth_threads and worker_threads must be positive" };
	if ((std::min)({ options.auth_timeout_ms, link.handshake_timeout_ms, link.ping_interval_ms, link.pong_timeout_ms }) <= 0) return { nullptr, "timeouts must be positive" };
	if (link.max_frame_length < kServiceFrameMinLength) return { nullptr, "max_frame_length is too small" };
	return { std::unique_ptr<ServiceServer>(new ServiceServer(std::make_shared<Core>(loop, std::move(options), std::move(authenticate)))), {} };
}

bool ServiceServer::add(ServiceRoute route) {
	const ServiceErrorCodes& errors = route.errors;
	if (route.operation == 0 || !route.run || errors.version_unsupported == 0 || errors.unauthenticated == 0 || errors.unavailable == 0) return false;
	const std::uint16_t operation = route.operation;
	return core_->routes.emplace(operation, std::move(route)).second;
}

bool ServiceServer::add(ServiceOperation operation) {
	if (!operation.handle) return false;
	ServiceRoute route{ operation.operation, operation.contract_version, operation.needs_subject, operation.errors, {} };
	const std::weak_ptr<Core> weak = core_;
	route.run = [weak, shared = std::make_shared<const ServiceOperation>(std::move(operation))](ServiceRequest request) {
		if (const auto core = weak.lock()) core->run_operation(shared, std::move(request));
	};
	return add(std::move(route));
}

int ServiceServer::listen(int port, const std::string& host) {
	const Listener listener = listen_tcp(host, port);
	const auto core = core_;
	core->loop.dispatch_sync([&] {
		const std::weak_ptr<Core> weak = core;
		core->acceptor = std::make_shared<ServiceAcceptor>(core->loop, listener, [weak](socket_t fd) {
			if (const auto self = weak.lock()) self->accept(fd);
			else close_socket(fd);
		});
		core->acceptor->start();
	});
	return listener.port;
}

void ServiceServer::close() {
	if (core_->stopping.exchange(true)) return;
	core_->loop.dispatch_sync([&] { core_->shutdown(); });
	//動いているものを待つ。その結果は、接続が無いので捨てられる
	core_->auth_pool.reset();
	core_->workers.reset();
}

void ServiceServer::reply(std::uint64_t connection, std::uint32_t request_id, ServiceFrameKind kind, std::string body, bool last) {
	const std::weak_ptr<Core> weak = core_;
	core_->loop.dispatch([weak, connection, request_id, kind, body = std::move(body), last] {
		if (const auto core = weak.lock()) core->reply(connection, request_id, kind, body, last);
	});
}

void ServiceServer::fail(std::uint64_t connection, std::uint32_t request_id, const ServiceFailure& failure) {
	const std::weak_ptr<Core> weak = core_;
	core_->loop.dispatch([weak, connection, request_id, failure] {
		if (const auto core = weak.lock()) core->fail(connection, request_id, failure);
	});
}

void ServiceServer::release(std::uint64_t connection, std::uint32_t request_id) {
	Core::Request* request = core_->find(connection, request_id);
	if (!request) return;
	Core::Connection& at = core_->connections.at(connection);
	core_->settle(at, *request);
	at.requests.erase(request_id);
}

bool ServiceServer::congested(std::uint64_t connection) const {
	const auto found = core_->connections.find(connection);
	return found != core_->connections.end() && found->second.link->congested();
}

std::string_view ServiceServer::peer(std::uint64_t connection) const {
	const auto found = core_->connections.find(connection);
	return found == core_->connections.end() ? std::string_view() : std::string_view(found->second.link->peer().name);
}

void ServiceServer::drop_peer(std::string_view service) {
	std::vector<std::shared_ptr<ServiceLink>> links;
	for (const auto& [id, connection] : core_->connections) {
		if (connection.link->peer().name == service) links.push_back(connection.link);
	}
	for (const auto& link : links) link->close("peer dropped");
}

void ServiceServer::on_disconnected(std::function<void(std::uint64_t connection)> notify) {
	core_->disconnected = std::move(notify);
}

void ServiceServer::on_drained(std::function<void(std::uint64_t connection)> notify) {
	core_->drained = std::move(notify);
}

}
