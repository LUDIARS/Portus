// Domain: service-connection
//単発の要求。1 つの要求に、答えか、答えられなかった理由を 1 回だけ返す
#include <utility>

#include "client_core.hpp"
#include "portus/cbor.hpp"

namespace portus {

namespace {

ServiceOutcome failed(ServiceOutcome::Kind kind, std::string reason) {
	return { kind, Json(), {}, std::move(reason) };
}

}

void ServiceClient::Core::start_call(ServiceCall call, std::function<void(ServiceOutcome)> done) {
	auto params = cbor_encode(call.params);
	if (!params.bytes || !call.params.is_object()) return done(failed(ServiceOutcome::Kind::unsent, "params cannot be encoded"));
	if (stopping.load()) return done(failed(ServiceOutcome::Kind::unsent, "client closed"));
	if (calls.size() >= options.max_waiting) return done(failed(ServiceOutcome::Kind::unsent, "too many requests are waiting"));
	const std::uint64_t ticket = next_call++;
	const std::weak_ptr<Core> weak = weak_from_this();
	const std::uint64_t timer = loop.set_timer(call.timeout_ms, [weak, ticket] {
		if (const auto self = weak.lock()) self->give_up(ticket, "timed out");
	});
	calls.emplace(ticket, Plain{ std::move(call), std::move(*params.bytes), std::move(done), timer, 0, false });
	if (open()) send_call(ticket);
}

void ServiceClient::Core::send_call(std::uint64_t ticket) {
	const auto found = calls.find(ticket);
	if (found == calls.end() || found->second.sent) return;
	const ServiceCall& call = found->second.call;
	const std::weak_ptr<Core> weak = weak_from_this();
	transmit(Draft{
		.who = { call.operation, call.contract_version, call.subject },
		.params = found->second.params,
		.take_id = [this, ticket]() -> std::optional<std::uint32_t> {	//Core が生きている間だけ呼ばれる
			const auto at = calls.find(ticket);
			if (at == calls.end()) return std::nullopt;	//資格を用意している間に、時間切れになった
			const std::uint32_t id = inbox.open_plain();
			plain_ids.emplace(id, ticket);
			at->second.request_id = id;
			at->second.sent = true;
			return id;
		},
		.dropped = [weak, ticket](Dropped why) {
			const auto self = weak.lock();
			//切れたのなら、次の接続で送り直す
			if (self && why == Dropped::no_credentials) self->give_up(ticket, "no credentials");
		},
	});
}

void ServiceClient::Core::finish_call(std::uint64_t ticket, ServiceOutcome outcome) {
	const auto found = calls.find(ticket);
	if (found == calls.end()) return;
	loop.cancel_timer(found->second.timer);
	const auto done = std::move(found->second.done);
	calls.erase(found);
	done(std::move(outcome));
}

void ServiceClient::Core::give_up(std::uint64_t ticket, const std::string& reason) {
	const auto found = calls.find(ticket);
	if (found == calls.end()) return;
	finish_call(ticket, failed(found->second.sent ? ServiceOutcome::Kind::unknown : ServiceOutcome::Kind::unsent, reason));
}

bool ServiceClient::Core::on_plain_answer(const ServiceFrame& frame) {
	if (frame.kind == ServiceFrameKind::push) return false;
	const auto found = plain_ids.find(frame.request_id);
	if (found == plain_ids.end()) return false;
	const std::uint64_t ticket = found->second;
	const auto current = link;
	if (frame.kind == ServiceFrameKind::response) {
		CborDecoded data = cbor_decode(frame.body);
		if (!data.value || !data.value->is_object()) {
			current->close("invalid response");
			return true;
		}
		plain_ids.erase(found);
		inbox.close_plain(frame.request_id);
		finish_call(ticket, { ServiceOutcome::Kind::answered, std::move(*data.value), {}, {} });
		return true;
	}
	const auto error = decode_service_error(frame.body);
	const CborDecoded diagnostics = error ? cbor_decode(error->diagnostics) : CborDecoded{};
	if (!error || !diagnostics.value || !diagnostics.value->is_array()) {
		current->close("invalid error");
		return true;
	}
	plain_ids.erase(found);
	inbox.close_plain(frame.request_id);
	finish_call(ticket, { ServiceOutcome::Kind::refused, Json(), { error->code, error->retryable, std::string(error->message), *diagnostics.value }, {} });
	return true;
}

void ServiceClient::Core::on_plain_disconnected() {
	const auto lost = std::exchange(plain_ids, {});
	for (const auto& [id, ticket] : lost) {
		inbox.close_plain(id);
		give_up(ticket, "connection lost");
	}
}

}
