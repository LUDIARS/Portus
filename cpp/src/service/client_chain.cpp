// Domain: service-connection
//チェーンの呼び出し。封筒を重ね、切れたか答えが来なければ ReadChain で確かめる
#include <algorithm>
#include <limits>
#include <utility>

#include "chain_core.hpp"
#include "client_core.hpp"
#include "portus/cbor.hpp"

namespace portus {

namespace {

using EndKind = ServiceChainEnd::Kind;

constexpr int kCancelRetryMs = 1000;
constexpr std::int64_t kMaxTimerMs = 60000;	//時計が大きく動いても、遅くともこの間隔で見直す

}

void ServiceClient::Core::start_chain(ServiceChainCall request, ServiceChainEvents events) {
	const ChainId id(request.context.chain, request.context.call);
	const std::int64_t now = chain_now_ms();
	auto call = std::make_shared<ChainCall>(request.context, request.timing, now);
	const auto refuse = [&](const char* reason) {
		if (events.ended) events.ended({ EndKind::unsent, {}, reason }, *call);
	};
	Json params = request.params;
	params.set("ctx", to_json(request.context));
	auto encoded = cbor_encode(params);
	if (!request.params.is_object() || !encoded.bytes || !parse_chain_context(to_json(request.context)).value || request.timing.timeout_ms <= 0) return refuse("the call is not valid");
	if (stopping.load()) return refuse("client closed");
	if (chains.contains(id)) return refuse("the same chain is already waiting");
	if (calls.size() + chains.size() >= options.max_waiting) return refuse("too many requests are waiting");
	Chain chain;
	chain.give_up_ms = now + request.timing.timeout_ms;	//送るまで
	chain.request = std::move(request);
	chain.params = std::move(*encoded.bytes);
	chain.events = std::move(events);
	chain.call = std::move(call);
	chains.emplace(id, std::move(chain));
	watch_chain(id);
	if (open()) resume_chain(id);
}

void ServiceClient::Core::resume_chain(const ChainId& id) {
	const auto found = chains.find(id);
	if (found == chains.end()) return;
	found->second.preparing = false;	//前の接続のために用意していた分は送られない
	send_chain(id, found->second.sent);
	const auto left = chains.find(id);	//資格を用意できずに終わることがある
	if (left != chains.end() && !left->second.cancel_id.empty()) send_cancel(id);
}

//read が真なら ReadChain、偽なら元の要求
void ServiceClient::Core::send_chain(const ChainId& id, bool read) {
	Chain& chain = chains.at(id);
	if (chain.preparing) return;
	chain.preparing = true;
	const ServiceChainCall& request = chain.request;
	const std::weak_ptr<Core> weak = weak_from_this();
	const std::weak_ptr<ChainCall> expected = chain.call;	//同じ識別で始め直したものと取り違えない
	const auto waiting = [expected](Core& self, const ChainId& at) -> Chain* {
		const auto found = self.chains.find(at);
		return found != self.chains.end() && found->second.call == expected.lock() ? &found->second : nullptr;
	};
	transmit(Draft{
		.who = read ? ServiceCredentialRequest{ kReadChainOperation, kChainContractVersion, request.subject } : ServiceCredentialRequest{ request.operation, request.contract_version, request.subject },
		.params = read ? *cbor_encode(to_json(chain.call->read_request())).bytes : chain.params,
		.take_id = [this, id, read, waiting]() -> std::optional<std::uint32_t> {	//Core が生きている間だけ呼ばれる
			Chain* at = waiting(*this, id);
			if (!at) return std::nullopt;
			at->preparing = false;
			const std::int64_t now = chain_now_ms();
			if (read) {
				at->call->read_sent(now);
			} else {
				if (!at->sent) {
					*at->call = ChainCall(at->request.context, at->request.timing, now);	//待つ時間は、送ってから数える
					at->sent_ms = now;
				}
				at->sent = true;
				at->give_up_ms = at->sent_ms + at->request.timing.timeout_ms + at->request.timing.margin_ms + options.chain_give_up_ms;
			}
			watch_chain(id);
			return read ? inbox.open_read(at->call) : inbox.open(at->call);
		},
		.dropped = [weak, id, read, waiting](Dropped why) {
			const auto self = weak.lock();
			Chain* at = self ? waiting(*self, id) : nullptr;
			if (!at || why == Dropped::disconnected) return;	//次の接続で送る
			at->preparing = false;
			if (!read && !at->sent) return self->end_chain(id, { EndKind::unsent, {}, "no credentials" });
			at->call->read_sent(chain_now_ms());	//間を置いて、また確かめる
			self->watch_chain(id);
		},
	});
}

void ServiceClient::Core::end_chain(const ChainId& id, const ServiceChainEnd& end) {
	auto taken = chains.extract(id);
	if (!taken) return;
	Chain& chain = taken.mapped();
	if (chain.timer != 0) loop.cancel_timer(chain.timer);
	if (chain.events.ended) chain.events.ended(end, *chain.call);
}

//次に確かめる時刻か、あきらめる時刻の早い方に合わせる
void ServiceClient::Core::watch_chain(const ChainId& id) {
	Chain& chain = chains.at(id);
	if (chain.timer != 0) loop.cancel_timer(chain.timer);
	std::int64_t due = chain.give_up_ms;
	const auto check = chain.call->check_due();
	if (chain.sent && check) due = (std::min)(due, *check);
	const std::int64_t delay = std::clamp<std::int64_t>(due - chain_now_ms(), 0, kMaxTimerMs);
	const std::weak_ptr<Core> weak = weak_from_this();
	chain.timer = loop.set_timer(static_cast<int>(delay), [weak, id] {
		if (const auto self = weak.lock()) self->check_chain(id);
	});
}

void ServiceClient::Core::check_chain(const ChainId& id) {
	const auto found = chains.find(id);
	if (found == chains.end()) return;
	Chain& chain = found->second;
	chain.timer = 0;
	const std::int64_t now = chain_now_ms();
	if (chain.give_up_ms <= now) return end_chain(id, { chain.sent ? EndKind::unknown : EndKind::unsent, {}, "timed out" });
	const auto check = chain.call->check_due();
	if (chain.sent && check && *check <= now) {
		if (open()) send_chain(id, true);
		else chain.call->read_sent(now);	//つながったら、そのときに読む
		if (chain.preparing) chain.call->read_sent(now);
	}
	watch_chain(id);
}

void ServiceClient::Core::on_envelope(const ServiceFrame& frame) {
	const auto current = link;
	const CborDecoded body = cbor_decode(frame.body);
	const auto parsed = body.value ? parse_chain_envelope(*body.value) : ChainParsed<ChainEnvelope>{};
	if (!parsed.value) return current->close("invalid envelope");
	const ChainEnvelope& envelope = *parsed.value;
	const std::int64_t now = chain_now_ms();
	const ChainInbox::Received received = frame.kind == ServiceFrameKind::push ? inbox.on_push(frame.request_id, envelope, now) : inbox.on_response(frame.request_id, envelope, now);
	const ChainId id = received.call ? ChainId(received.call->context().chain, received.call->context().call) : ChainId();
	const auto found = chains.find(id);
	const bool waiting = found != chains.end() && found->second.call == received.call;	//あきらめたチェーンの続きは捨てる
	if (received.verdict == ChainInbox::Verdict::broken) {
		if (waiting) end_chain(id, { EndKind::unknown, {}, "the peer broke the contract" });
		return current->close("answer does not match the request");
	}
	if (!waiting) return;
	const auto advanced = found->second.events.advanced;
	const auto call = received.call;
	if (received.verdict == ChainInbox::Verdict::advanced && advanced) advanced(envelope, *call);
	if (!chains.contains(id)) return;	//advanced の中で閉じられた
	if (call->finished()) return end_chain(id, { EndKind::finished, {}, {} });
	watch_chain(id);
}

void ServiceClient::Core::on_chain_error(const ServiceFrame& frame) {
	const auto current = link;
	const auto error = decode_service_error(frame.body);
	const ChainInbox::Received received = inbox.on_error(frame.request_id);
	if (!error || received.verdict == ChainInbox::Verdict::broken) return current->close("answer to an unknown request");
	if (!received.call) return;
	const ChainId id(received.call->context().chain, received.call->context().call);
	const auto found = chains.find(id);
	if (found == chains.end() || found->second.call != received.call) return;
	const ServiceFailure failure{ error->code, error->retryable, std::string(error->message), cbor_decode(error->diagnostics).value.value_or(Json::array()) };
	if (received.read) return on_read_refused(id, failure);
	end_chain(id, { EndKind::refused, failure, {} });
}

//続きを読めなかった。元の要求が断られたとは限らない
void ServiceClient::Core::on_read_refused(const ChainId& id, const ServiceFailure& failure) {
	const Chain& chain = chains.at(id);
	if (failure.retryable) return watch_chain(id);	//read_sent が延ばした時刻に、また確かめる
	const bool no_record = failure.code == static_cast<std::uint16_t>(ChainError::not_found);
	const bool may_repeat = chain.request.durable && chain_now_ms() - chain.sent_ms < chain.request.retain_ms;
	if (no_record && may_repeat && !chain.call->root()) return send_chain(id, false);
	end_chain(id, { EndKind::unknown, failure, "the chain cannot be read" });
}

void ServiceClient::Core::cancel_chain(const ChainId& id, const std::string& cancel_id, const std::string& reason) {
	const auto found = chains.find(id);
	if (found == chains.end()) return;
	Chain& chain = found->second;
	if (!chain.sent) return end_chain(id, { EndKind::withdrawn, {}, "cancelled before it was sent" });
	chain.cancel_id = cancel_id;
	chain.cancel_reason = reason;
	if (open()) send_cancel(id);
}

void ServiceClient::Core::send_cancel(const ChainId& id) {
	const Chain& chain = chains.at(id);
	const std::weak_ptr<Core> weak = weak_from_this();
	ServiceCall call{ kCancelChainOperation, kChainContractVersion, to_json(CancelChainRequest{ id.first, id.second, chain.cancel_id, chain.cancel_reason }), chain.request.subject, 10000 };
	start_call(std::move(call), [weak, id, cancel_id = chain.cancel_id](const ServiceOutcome& outcome) {
		const auto self = weak.lock();
		if (!self) return;
		const auto found = self->chains.find(id);
		if (found == self->chains.end() || found->second.cancel_id != cancel_id) return;
		//まだ受け付ける前に届くと、記録が無いと答えが来る
		const bool early = outcome.kind == ServiceOutcome::Kind::refused && (outcome.failure.retryable || outcome.failure.code == static_cast<std::uint16_t>(ChainError::not_found));
		const bool settled = outcome.kind == ServiceOutcome::Kind::answered || (outcome.kind == ServiceOutcome::Kind::refused && !early);
		if (!settled) return self->retry_cancel(id);
		found->second.cancel_id.clear();
		if (outcome.kind == ServiceOutcome::Kind::refused) self->options.log.warn("chain cannot be cancelled", Json::object({ { "peer", self->options.peer }, { "chain", id.first }, { "code", outcome.failure.code } }));
	});
}

void ServiceClient::Core::retry_cancel(const ChainId& id) {
	if (stopping.load()) return;
	const std::weak_ptr<Core> weak = weak_from_this();
	loop.set_timer(kCancelRetryMs, [weak, id] {
		const auto self = weak.lock();
		if (!self || !self->open()) return;	//つながったら resume_chain が送る
		const auto found = self->chains.find(id);
		if (found != self->chains.end() && !found->second.cancel_id.empty()) self->send_cancel(id);
	});
}

}
