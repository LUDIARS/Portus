// Domain: service-connection
//接続を張り、切れたら張り直す。届いたフレームを振り分ける
#include <algorithm>
#include <exception>
#include <future>
#include <stdexcept>
#include <utility>

#include "client_core.hpp"

namespace portus {

ServiceClient::Core::Core(EventLoop& loop, ServiceClientOptions options)
	: loop(loop)
	, options(std::move(options))
	, pool(std::make_unique<ThreadPool>(this->options.credential_threads)) {}

void ServiceClient::Core::connect() {
	if (stopping.load()) return;
	const std::weak_ptr<Core> weak = weak_from_this();
	dialer = std::make_shared<ServiceDialer>(loop, options.host, options.port, options.connect_timeout_ms, [weak](socket_t fd, const std::string& reason) {
		if (const auto self = weak.lock()) self->on_dialed(fd, reason);
		else if (fd != kInvalidSocket) close_socket(fd);
	});
	dialer->start(*pool);
}

void ServiceClient::Core::on_dialed(socket_t fd, const std::string& reason) {
	if (fd == kInvalidSocket) return retry_later(reason);
	const std::weak_ptr<Core> weak = weak_from_this();
	const auto was_open = std::make_shared<bool>(false);
	link = std::make_shared<ServiceLink>(loop, fd, options.link);
	const bool ready = link->start(options.tls, ServiceLink::Events{
		.opened = [weak, was_open] {
			const auto self = weak.lock();
			if (!self) return;
			if (self->link->peer().name != self->options.peer) return self->link->close("connected to another service");
			*was_open = true;
			self->on_opened();
		},
		.frame = [weak](ServiceFrame frame) {
			if (const auto self = weak.lock()) self->on_frame(std::move(frame));
		},
		.drained = {},
		.closed = [weak, was_open](const std::string& why) {
			if (const auto self = weak.lock()) self->on_closed(*was_open, why);
		},
	});
	if (ready) return;
	link.reset();
	retry_later("cannot prepare tls");
}

void ServiceClient::Core::on_opened() {
	options.log.info("service connected", Json::object({ { "peer", options.peer } }));
	if (on_state) on_state(true, {});
	std::vector<std::uint64_t> waiting;
	for (const auto& [ticket, plain] : calls) waiting.push_back(ticket);
	for (const std::uint64_t ticket : waiting) send_call(ticket);
	std::vector<ChainId> chained;
	for (const auto& [id, chain] : chains) chained.push_back(id);
	for (const ChainId& id : chained) resume_chain(id);
}

void ServiceClient::Core::on_closed(bool was_open, const std::string& reason) {
	link.reset();
	on_plain_disconnected();
	(void)inbox.on_disconnect();	//待っているチェーンは chains が持つ
	if (was_open && on_state) on_state(false, reason);
	retry_later(reason);
}

void ServiceClient::Core::retry_later(const std::string& reason) {
	if (stopping.load()) return;
	options.log.warn("service is not connected", Json::object({ { "peer", options.peer }, { "reason", reason }, { "retryMs", retry_ms } }));
	const std::weak_ptr<Core> weak = weak_from_this();
	retry_timer = loop.set_timer(retry_ms, [weak] {
		const auto self = weak.lock();
		if (!self) return;
		self->retry_timer = 0;
		self->connect();
	});
	retry_ms = (std::min)(retry_ms * 2, options.reconnect_max_ms);
}

void ServiceClient::Core::shutdown() {
	if (retry_timer != 0) loop.cancel_timer(retry_timer);
	retry_timer = 0;
	if (dialer) dialer->cancel();
	dialer.reset();
	if (const auto current = link) current->close("client closed");
	std::vector<std::uint64_t> waiting;
	for (const auto& [ticket, plain] : calls) waiting.push_back(ticket);
	for (const std::uint64_t ticket : waiting) give_up(ticket, "client closed");
	while (!chains.empty()) {
		const auto& [id, chain] = *chains.begin();
		end_chain(ChainId(id), { chain.sent ? ServiceChainEnd::Kind::unknown : ServiceChainEnd::Kind::unsent, {}, "client closed" });
	}
}

void ServiceClient::Core::on_frame(ServiceFrame frame) {
	retry_ms = options.reconnect_min_ms;	//相手がこちらを受け入れた。ハンドシェイクが終わっただけでは分からない
	const auto current = link;
	if (frame.kind == ServiceFrameKind::request) return current->close("unexpected request from a server");
	if (on_plain_answer(frame)) return;
	if (frame.kind == ServiceFrameKind::error) return on_chain_error(frame);
	on_envelope(frame);
}

//資格を用意してから送る。用意している間に接続が切れたら送らない
void ServiceClient::Core::transmit(Draft draft) {
	const auto shared = std::make_shared<Draft>(std::move(draft));
	const std::weak_ptr<Core> weak = weak_from_this();
	const std::weak_ptr<ServiceLink> target = link;
	const bool queued = !stopping.load() && pool->submit([this, weak, target, shared] {
		if (stopping.load()) return;
		auto credentials = std::make_shared<std::optional<ServiceCredentials>>(prepare(shared->who));
		loop.post([weak, target, shared, credentials] {
			const auto self = weak.lock();
			const auto current = target.lock();
			if (!self) return;
			if (!*credentials) return shared->dropped(Dropped::no_credentials);
			if (!current || current != self->link || !current->open()) return shared->dropped(Dropped::disconnected);
			const auto body = encode_service_request({ shared->who.operation, shared->who.contract_version, (*credentials)->service_auth, (*credentials)->subject_auth, shared->params });
			if (!body) return shared->dropped(Dropped::no_credentials);
			if (const auto id = shared->take_id()) current->send(ServiceFrameKind::request, *id, *body);
		});
	});
	if (!queued) shared->dropped(Dropped::no_credentials);
}

//worker スレッドで動く
std::optional<ServiceCredentials> ServiceClient::Core::prepare(const ServiceCredentialRequest& who) const {
	try {
		std::optional<ServiceCredentials> made = options.credentials(who);
		if (made && !made->service_auth.empty()) return made;
	} catch (const std::exception& error) {
		options.log.error("service credentials failed", Json::object({ { "peer", options.peer }, { "error", error.what() } }));
	} catch (...) {
		options.log.error("service credentials failed", Json::object({ { "peer", options.peer }, { "error", "unknown exception" } }));
	}
	return std::nullopt;
}

ServiceClient::ServiceClient(std::shared_ptr<Core> core) : core_(std::move(core)) {}

ServiceClient::~ServiceClient() {
	close();
}

ServiceClient::Created ServiceClient::create(EventLoop& loop, ServiceClientOptions options) {
	const ServiceLinkOptions& link = options.link;
	if (!options.tls || options.tls->role() != TlsRole::client) return { nullptr, "tls must be a client context" };
	if (options.host.empty() || options.port <= 0 || options.port > 65535) return { nullptr, "host and port are required" };
	if (options.peer.empty()) return { nullptr, "peer is required" };
	if (!options.credentials) return { nullptr, "credentials is required" };
	if (options.credential_threads == 0) return { nullptr, "credential_threads must be positive" };
	if ((std::min)({ options.connect_timeout_ms, options.reconnect_min_ms, link.handshake_timeout_ms, link.ping_interval_ms, link.pong_timeout_ms }) <= 0) return { nullptr, "timeouts must be positive" };
	if (options.chain_give_up_ms < 0) return { nullptr, "chain_give_up_ms must not be negative" };
	if (options.reconnect_max_ms < options.reconnect_min_ms) return { nullptr, "reconnect_max_ms is smaller than reconnect_min_ms" };
	if (link.max_frame_length < kServiceFrameMinLength) return { nullptr, "max_frame_length is too small" };
	return { std::unique_ptr<ServiceClient>(new ServiceClient(std::make_shared<Core>(loop, std::move(options)))), {} };
}

void ServiceClient::start(std::function<void(bool connected, const std::string& reason)> on_state) {
	core_->loop.dispatch_sync([&] {
		if (std::exchange(core_->started, true)) return;
		core_->on_state = std::move(on_state);
		core_->retry_ms = core_->options.reconnect_min_ms;
		core_->connect();
	});
}

void ServiceClient::close() {
	if (core_->stopping.exchange(true)) return;
	core_->loop.dispatch_sync([&] { core_->shutdown(); });
	core_->pool.reset();
}

void ServiceClient::call(ServiceCall call, std::function<void(ServiceOutcome outcome)> done) {
	//積んだ後に client が無くなっても、done は必ず呼ぶ
	core_->loop.dispatch([core = core_, call = std::move(call), done = std::move(done)] { core->start_call(call, done); });
}

ServiceOutcome ServiceClient::call_and_wait(ServiceCall call) {
	if (core_->loop.in_loop_thread()) throw std::logic_error("call_and_wait would block the event loop");
	const auto answer = std::make_shared<std::promise<ServiceOutcome>>();
	auto done = answer->get_future();
	this->call(std::move(call), [answer](ServiceOutcome outcome) { answer->set_value(std::move(outcome)); });
	return done.get();
}

void ServiceClient::call_chain(ServiceChainCall call, ServiceChainEvents events) {
	//積んだ後に client が無くなっても、ended は必ず呼ぶ
	core_->loop.dispatch([core = core_, call = std::move(call), events = std::move(events)] { core->start_chain(call, events); });
}

void ServiceClient::cancel_chain(const std::string& chain, const std::string& call, const std::string& cancel_id, const std::string& reason) {
	core_->loop.dispatch([weak = std::weak_ptr<Core>(core_), id = Core::ChainId(chain, call), cancel_id, reason] {
		if (const auto core = weak.lock()) core->cancel_chain(id, cancel_id, reason);
	});
}

}
