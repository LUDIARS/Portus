// Domain: service-connection
//要求を ChainHost へ渡し、操作を始める
#include "portus/chain_service.hpp"

#include <chrono>
#include <utility>

#include "chain_core.hpp"

namespace portus {

namespace {

constexpr ServiceErrorCodes kChainErrors{
	.version_unsupported = static_cast<std::uint16_t>(ChainError::version_unsupported),
	.unauthenticated = static_cast<std::uint16_t>(ChainError::unauthenticated),
	.unavailable = static_cast<std::uint16_t>(ChainError::unavailable),
};

ServiceFailure failure_of(ChainError error) {
	return { static_cast<std::uint16_t>(error), chain_error_retryable(error), to_string(error), Json::array() };
}

ChainPeer peer_of(const ServiceCaller& caller) {
	return { caller.service, caller.subject };
}

ChainDestination destination_of(const ServiceRequest& request) {
	return { request.connection, request.request_id, ChainEncoding::cbor };
}

}

std::int64_t chain_now_ms() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

ChainWork::ChainWork(std::weak_ptr<Access> access, ChainKey key) : access_(std::move(access)), key_(std::move(key)) {}

void ChainWork::update(std::function<void(ChainTree& tree)> change) const {
	const auto access = access_.lock();
	if (!access) return;
	access->event_loop().dispatch([weak = access_, key = key_, change = std::move(change)] {
		if (const auto self = weak.lock()) self->update(key, change);
	});
}

std::optional<ChainContext> ChainWork::child_context(const std::string& unit) const {
	const auto access = access_.lock();
	return access ? access->child_context(key_, unit) : std::nullopt;
}

ChainService::Core::Core(EventLoop& loop, ServiceServer& server, ChainServiceOptions options)
	: loop(loop)
	, server(server)
	, options(std::move(options))
	, host(this->options.host)
	, storing(std::make_unique<ThreadPool>(1, this->options.host.max_records)) {}

void ChainService::Core::update(const ChainKey& key, const std::function<void(ChainTree& tree)>& change) {
	ChainTree* tree = stopping.load() ? nullptr : host.tree(key);
	if (!tree) return;
	change(*tree);
	ChainHostOutput out;
	host.flush(key, chain_now_ms(), out);
	process(std::move(out));
	drop_finished(key);
}

//終わって、止めるべき単位も残っていなければ、もう操作を呼ばない
void ChainService::Core::drop_finished(const ChainKey& key) {
	const ChainTree* tree = host.tree(key);
	if (!tree || (tree->finished() && !tree->has_stops())) running.erase(key);
}

std::optional<ChainContext> ChainService::Core::child_context(const ChainKey& key, const std::string& unit) const {
	return host.child_context(key, unit, chain_now_ms());
}

void ChainService::Core::fail(const ServiceRequest& request, ChainError error) {
	server.fail(request.connection, request.request_id, failure_of(error));
}

void ChainService::Core::accept(const std::shared_ptr<const ChainServiceOperation>& operation, ServiceRequest request) {
	if (stopping.load()) return fail(request, ChainError::unavailable);
	const Json* ctx = request.params.find("ctx");
	const auto context = ctx ? parse_chain_context(*ctx) : ChainParsed<ChainContext>{};
	if (!context.value) return fail(request, ChainError::invalid_argument);
	if (operation->check) {
		if (const auto refused = operation->check(request.caller, request.params)) return server.fail(request.connection, request.request_id, *refused);
	}
	const ChainOperation& declaration = operation->declaration;
	std::string digest = chain_request_digest(declaration.operation, declaration.contract_version, request.params, operation->waiting_keys);
	ChainHostOutput out;
	const ChainAdmission admission = host.accept(peer_of(request.caller), declaration, *context.value, std::move(digest), destination_of(request), chain_now_ms(), out);
	if (admission.kind == ChainAdmission::Kind::refused) return fail(request, admission.error);
	const ChainKey key{ request.caller.service, context.value->chain, context.value->call };
	if (admission.kind == ChainAdmission::Kind::started) {
		running.emplace(key, operation);
		if (declaration.durable) unstarted.emplace(key, request.params);
	}
	process(std::move(out));
	if (admission.kind == ChainAdmission::Kind::started && !declaration.durable) begin(key, request.params);
}

//受け付けた後、始める前に取り消されたか期限が来ていれば、始めない
void ChainService::Core::begin(const ChainKey& key, const Json& params) {
	const auto found = running.find(key);
	const ChainTree* tree = host.tree(key);
	if (found == running.end() || !tree || tree->finished() || tree->cancel_requested() || tree->revoked()) return;
	const auto operation = found->second;	//begin の中で終わると running から消える
	operation->begin(ChainWork(weak_from_this(), key), params);
}

void ChainService::Core::read(const ServiceRequest& request) {
	const auto parsed = parse_read_chain(request.params);
	if (!parsed.value) return fail(request, ChainError::invalid_argument);
	if (stopping.load()) return fail(request, ChainError::unavailable);
	ChainHostOutput out;
	if (const auto error = host.read(peer_of(request.caller), *parsed.value, destination_of(request), chain_now_ms(), out)) return fail(request, *error);
	process(std::move(out));
}

void ChainService::Core::cancel(const ServiceRequest& request) {
	const auto parsed = parse_cancel_chain(request.params);
	if (!parsed.value) return fail(request, ChainError::invalid_argument);
	if (stopping.load()) return fail(request, ChainError::unavailable);
	ChainHostOutput out;
	const auto result = host.cancel(peer_of(request.caller), *parsed.value, chain_now_ms(), out);
	if (result.error) return fail(request, *result.error);
	const CancelAnswer answer{ request.connection, request.request_id, result.reply };
	const ChainKey key{ request.caller.service, parsed.value->chain, parsed.value->call };
	//durable なら、取消の記録を保存してから答える。書いている途中の保存には入っていないので、書き直す
	const auto saving = savings.find(key);
	const bool written = out.save.empty() && (saving == savings.end() || result.reply.disposition == CancelDisposition::already_terminal);
	if (written) {
		answer_cancel(answer);
	} else {
		Saving& next = savings[key];
		next.answers.push_back(answer);
		next.again = true;
	}
	process(std::move(out));
}

void ChainService::Core::shutdown() {
	if (timer != 0) loop.cancel_timer(timer);
	timer = 0;
	server.on_disconnected({});
	server.on_drained({});
}

ChainService::ChainService(std::shared_ptr<Core> core) : core_(std::move(core)) {}

ChainService::~ChainService() {
	close();
}

ChainService::Created ChainService::create(EventLoop& loop, ServiceServer& server, ChainServiceOptions options) {
	if (options.save_retry_ms <= 0) return { nullptr, "save_retry_ms must be positive" };
	auto core = std::make_shared<Core>(loop, server, std::move(options));
	const std::weak_ptr<Core> weak = core;
	const bool added = server.add(ServiceRoute{ kReadChainOperation, kChainContractVersion, false, kChainErrors, [weak](const ServiceRequest& request) {
		if (const auto self = weak.lock()) self->read(request);
	} }) && server.add(ServiceRoute{ kCancelChainOperation, kChainContractVersion, false, kChainErrors, [weak](const ServiceRequest& request) {
		if (const auto self = weak.lock()) self->cancel(request);
	} });
	if (!added) return { nullptr, "the server already has chain operations" };
	server.on_disconnected([weak](std::uint64_t connection) {
		if (const auto self = weak.lock()) self->host.drop_connection(connection);
	});
	server.on_drained([weak](std::uint64_t connection) {
		if (const auto self = weak.lock()) self->set_writable(connection, true);
	});
	return { std::unique_ptr<ChainService>(new ChainService(std::move(core))), {} };
}

std::optional<std::string> ChainService::add(ChainServiceOperation operation) {
	const ChainOperation& declaration = operation.declaration;
	if (!operation.begin) return "begin is required";
	if (!chain_name_valid(declaration.root_name)) return "root_name is not a valid name";
	if (declaration.timeout_ms <= 0 || declaration.wait_ms < 0 || declaration.retain_ms < 0) return "timeout_ms is required";
	if (declaration.cancellable && !operation.stop) return "a cancellable operation needs stop";
	if (declaration.durable && !core_->options.store.save) return "a durable operation needs a store";
	ServiceRoute route{ declaration.operation, declaration.contract_version, operation.needs_subject, operation.errors, {} };
	const std::weak_ptr<Core> weak = core_;
	const auto shared = std::make_shared<const ChainServiceOperation>(std::move(operation));
	route.run = [weak, shared](ServiceRequest request) {
		if (const auto self = weak.lock()) self->accept(shared, std::move(request));
	};
	if (!core_->server.add(std::move(route))) return "the operation number is in use or its error codes are missing";
	core_->operations.emplace(shared->declaration.operation, shared);
	return std::nullopt;
}

bool ChainService::restore(const ChainRecord& record) {
	const auto found = core_->operations.find(record.operation);
	if (found == core_->operations.end()) return false;
	bool restored = false;
	core_->loop.dispatch_sync([&] {
		ChainHostOutput out;
		restored = core_->host.restore(record, found->second->declaration, chain_now_ms(), out);
		core_->process(std::move(out));
	});
	return restored;
}

void ChainService::revoke_subject(const std::string& subject) {
	core_->loop.dispatch([weak = std::weak_ptr<Core>(core_), subject] {
		const auto self = weak.lock();
		if (!self || self->stopping.load()) return;
		ChainHostOutput out;
		self->host.revoke_subject(subject, chain_now_ms(), out);
		self->process(std::move(out));
	});
}

void ChainService::revoke_all_subjects() {
	core_->loop.dispatch([weak = std::weak_ptr<Core>(core_)] {
		const auto self = weak.lock();
		if (!self || self->stopping.load()) return;
		ChainHostOutput out;
		self->host.revoke_all_subjects(chain_now_ms(), out);
		self->process(std::move(out));
	});
}

void ChainService::close() {
	if (core_->stopping.exchange(true)) return;
	core_->loop.dispatch_sync([&] { core_->shutdown(); });
	core_->storing.reset();
}

}
