// Domain: service-connection
//要求 1 つを、決まった順に確かめて、操作へ渡す
#include <exception>
#include <utility>

#include "portus/cbor.hpp"
#include "server_core.hpp"

namespace portus {

struct ServiceServer::Core::Admission {
	ServiceCaller caller;
	Json params;
	std::optional<ServiceFailure> failure;	//断るとき
};

namespace {

ServiceFailure unavailable(const ServiceErrorCodes& errors, const char* message) {
	return { errors.unavailable, true, message, Json::array() };
}

ServiceFailure unauthenticated(const ServiceErrorCodes& errors) {
	return { errors.unauthenticated, false, "unauthenticated", Json::array() };
}

ServiceFailure malformed(const char* message) {
	return { kTransportMalformed, false, message, Json::array() };
}

}

void ServiceServer::Core::on_frame(std::uint64_t connection, ServiceFrame frame) {
	if (frame.kind == ServiceFrameKind::request) return on_request(connection, std::move(frame));
	const auto link = connections.at(connection).link;	//閉じると connections から消える
	link->close("unexpected frame from a client");
}

void ServiceServer::Core::on_request(std::uint64_t connection, ServiceFrame frame) {
	Connection& at = connections.at(connection);
	const std::uint32_t id = frame.request_id;
	if (at.requests.contains(id)) {
		const auto link = at.link;
		return link->close("request id is already in use");
	}
	at.requests.emplace(id, Request{ next_ticket++, 0, frame.body.size(), false });
	++at.unanswered;
	unanswered_bytes += frame.body.size();

	const auto request = decode_service_request(frame.body);
	if (!request) return fail(connection, id, malformed("malformed request"));
	const auto found = routes.find(request->operation);
	if (found == routes.end()) return fail(connection, id, { kTransportOperationUnknown, false, "unknown operation", Json::array() });
	const ServiceRoute& route = found->second;
	if (request->contract_version != route.contract_version) return fail(connection, id, { route.errors.version_unsupported, false, "unsupported contract version", Json::array() });
	if (request->service_auth.empty() || (route.needs_subject && request->subject_auth.empty())) return fail(connection, id, unauthenticated(route.errors));
	if (at.unanswered > options.max_unanswered || unanswered_bytes > options.max_unanswered_bytes) return fail(connection, id, unavailable(route.errors, "too many requests"));
	start_verification(connection, id, route, std::move(frame.body));
}

void ServiceServer::Core::start_verification(std::uint64_t connection, std::uint32_t request_id, const ServiceRoute& route, std::string body) {
	Request& request = *find(connection, request_id);
	const std::uint64_t ticket = request.ticket;
	//route は routes から消さないので、Core が生きている間は使える。検証のプールは close が待つ
	const std::weak_ptr<Core> weak = weak_from_this();
	request.timer = loop.set_timer(options.auth_timeout_ms, [weak, connection, request_id, ticket, &route] {
		const auto self = weak.lock();
		if (self) self->admit(connection, request_id, ticket, route, Admission{ {}, {}, unavailable(route.errors, "authentication timed out") });
	});
	const bool queued = !stopping.load() && auth_pool->submit([this, weak, &route, connection, request_id, ticket, peer = connections.at(connection).link->peer(), body = std::move(body)] {
		if (stopping.load()) return;
		auto admission = std::make_shared<Admission>(verify(route, peer, body));
		loop.post([weak, connection, request_id, ticket, &route, admission] {
			if (const auto self = weak.lock()) self->admit(connection, request_id, ticket, route, std::move(*admission));
		});
	});
	if (!queued) fail(connection, request_id, unavailable(route.errors, "too many requests"));
}

//worker スレッドで動く
ServiceServer::Core::Admission ServiceServer::Core::verify(const ServiceRoute& route, const TlsPeer& peer, const std::string& body) const {
	const auto request = decode_service_request(body);
	if (!request) return { {}, {}, malformed("malformed request") };
	ServiceAuthResult result = ServiceAuthRefusal::unavailable;
	try {
		result = authenticate({ request->operation, request->contract_version, peer.name, peer.key_sha256, request->service_auth, request->subject_auth });
	} catch (const std::exception& error) {
		options.log.error("service authentication failed", Json::object({ { "peer", peer.name }, { "error", error.what() } }));
	} catch (...) {
		options.log.error("service authentication failed", Json::object({ { "peer", peer.name }, { "error", "unknown exception" } }));
	}
	const auto* caller = std::get_if<ServiceCaller>(&result);
	if (!caller) {
		const bool invalid = std::get<ServiceAuthRefusal>(result) == ServiceAuthRefusal::invalid;
		return { {}, {}, invalid ? unauthenticated(route.errors) : unavailable(route.errors, "authentication is unavailable") };
	}
	//資格の主体が接続の相手と違う・証明が付いているのに利用者が分からない要求を、弱い主体に読み替えない
	const bool subject_matches = caller->subject.empty() == request->subject_auth.empty();
	if (caller->service != peer.name || !subject_matches) return { {}, {}, unauthenticated(route.errors) };

	CborDecoded params = cbor_decode(request->params);
	if (!params.value || !params.value->is_object()) return { {}, {}, malformed("params must be one CBOR map") };
	return { *caller, std::move(*params.value), std::nullopt };
}

void ServiceServer::Core::admit(std::uint64_t connection, std::uint32_t request_id, std::uint64_t ticket, const ServiceRoute& route, Admission admission) {
	Request* request = find(connection, request_id);
	if (!request || request->answered || request->ticket != ticket) return;	//時間切れで答えたか、接続が切れた
	if (request->timer != 0) loop.cancel_timer(request->timer);
	request->timer = 0;
	if (admission.failure) return fail(connection, request_id, *admission.failure);
	route.run(ServiceRequest{ connection, request_id, std::move(admission.caller), std::move(admission.params) });
}

void ServiceServer::Core::run_operation(const std::shared_ptr<const ServiceOperation>& operation, ServiceRequest request) {
	const std::uint64_t connection = request.connection;
	const std::uint32_t request_id = request.request_id;
	const std::weak_ptr<Core> weak = weak_from_this();
	const bool queued = !stopping.load() && workers->submit([this, weak, operation, request = std::make_shared<const ServiceRequest>(std::move(request))] {
		if (stopping.load()) return;
		auto answer = std::make_shared<const ServiceAnswer>(handle(*operation, *request));
		loop.post([weak, connection = request->connection, request_id = request->request_id, errors = operation->errors, answer] {
			if (const auto self = weak.lock()) self->answer(connection, request_id, errors, *answer);
		});
	});
	if (!queued) fail(connection, request_id, unavailable(operation->errors, "too many requests"));
}

//worker スレッドで動く。例外の中身は、相手に返さず記録だけする
ServiceAnswer ServiceServer::Core::handle(const ServiceOperation& operation, const ServiceRequest& request) const {
	try {
		return operation.handle(request.caller, request.params);
	} catch (const std::exception& error) {
		options.log.error("service operation failed", Json::object({ { "operation", operation.operation }, { "error", error.what() } }));
	} catch (...) {
		options.log.error("service operation failed", Json::object({ { "operation", operation.operation }, { "error", "unknown exception" } }));
	}
	return unavailable(operation.errors, "the operation failed");
}

void ServiceServer::Core::answer(std::uint64_t connection, std::uint32_t request_id, const ServiceErrorCodes& errors, const ServiceAnswer& answer) {
	if (const auto* failure = std::get_if<ServiceFailure>(&answer)) return fail(connection, request_id, *failure);
	const Json& data = std::get<Json>(answer);
	const auto body = cbor_encode(data, CborLimits{ .max_bytes = kServiceFrameDefaultMaxLength - kServiceFrameMinLength });
	if (data.is_object() && body.bytes) return reply(connection, request_id, ServiceFrameKind::response, *body.bytes, true);
	options.log.error("service answer cannot be sent", Json::object({ { "reason", data.is_object() ? to_string(body.failure) : "not a map" } }));
	fail(connection, request_id, { errors.unavailable, false, "the answer cannot be sent", Json::array() });
}

}
