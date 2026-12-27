// Domain: service-chain
//1 本の接続の両端が、それぞれ呼ぶ側にも呼ばれる側にもなる。番号は向きごとに別なので、同じ値を同時に使ってよい
#include <memory>
#include <string>
#include <vector>

#include "portus/cbor.hpp"
#include "portus/chain_call.hpp"
#include "portus/chain_host.hpp"
#include "test.hpp"

using portus::ChainCall;
using portus::ChainChange;
using portus::ChainContext;
using portus::ChainHost;
using portus::ChainHostOutput;
using portus::ChainInbox;
using portus::ChainKey;
using portus::ChainState;
using portus::Json;
using portus::ServiceFrameKind;
using portus::ServiceFrameSide;

namespace {

constexpr std::uint64_t kConnection = 1;

portus::ChainOperation operation() {
	portus::ChainOperation out;
	out.operation = 0x7001;
	out.root_name = "work";
	out.timeout_ms = 60000;
	out.read_only = true;
	return out;
}

struct Endpoint {
	explicit Endpoint(std::string service) : name(std::move(service)) {}

	//相手から届いたフレームを、台帳か待っている呼び出しへ渡す
	void receive(const portus::ServiceFrame& frame, const std::string& peer, std::int64_t now) {
		if (portus::service_frame_side(frame.kind) == ServiceFrameSide::callee) {
			const auto request = portus::decode_service_request(frame.body);
			const Json params = *portus::cbor_decode(request->params).value;
			const auto context = portus::parse_chain_context(params.at("ctx")).value;
			const auto digest = portus::chain_request_digest(request->operation, request->contract_version, params);
			const auto admission = host.accept({ peer, "" }, operation(), *context, digest, { kConnection, frame.request_id }, now, out);
			CHECK(admission.kind == portus::ChainAdmission::Kind::started);
			accepted.push_back({ peer, context->chain, context->call });
			return;
		}
		CHECK(inbox.waits_for(frame.request_id) == ChainInbox::Waits::chain);
		const auto envelope = portus::parse_chain_envelope(*portus::cbor_decode(frame.body).value).value;
		const auto received = frame.kind == ServiceFrameKind::response ? inbox.on_response(frame.request_id, *envelope, now) : inbox.on_push(frame.request_id, *envelope, now);
		CHECK(received.verdict != ChainInbox::Verdict::broken);
	}

	std::uint32_t call(const std::shared_ptr<ChainCall>& target) {
		const Json params = Json::object({ { "ctx", portus::to_json(target->context()) } });
		const std::string bytes = *portus::cbor_encode(params).bytes;
		const auto id = inbox.open(target);
		sending.push_back(portus::ServiceFrame{
			.kind = ServiceFrameKind::request,
			.request_id = static_cast<std::uint16_t>(id),
			.end_stream = true,
			.body = *portus::encode_service_request({ 0x7001, 1, "x", {}, bytes }),
		});
		return id;
	}

	std::vector<portus::ServiceFrame> take() {
		auto frames = std::move(sending);
		sending.clear();
		for (auto& frame : out.frames) {
			frames.push_back(portus::ServiceFrame{
				.kind = frame.kind,
				.request_id = static_cast<std::uint16_t>(frame.to.request_id),
				.end_stream = frame.kind == ServiceFrameKind::error,
				.body = std::move(frame.body),
			});
		}
		out = ChainHostOutput{};
		return frames;
	}

	std::string name;
	ChainHost host;
	ChainInbox inbox;
	ChainHostOutput out;
	std::vector<ChainKey> accepted;
	std::vector<portus::ServiceFrame> sending;
};

void exchange(Endpoint& a, Endpoint& b, std::int64_t now) {
	for (int round = 0; round < 4; ++round) {
		for (const auto& frame : a.take()) b.receive(frame, a.name, now);
		for (const auto& frame : b.take()) a.receive(frame, b.name, now);
	}
}

void complete(Endpoint& endpoint, const ChainKey& key, std::int64_t now) {
	auto& tree = *endpoint.host.tree(key);
	CHECK_EQ(tree.set_data(Json::object({ { "by", endpoint.name } }), now), ChainChange::ok);
	CHECK_EQ(tree.finish(key.call, now), ChainChange::ok);
	endpoint.host.flush(key, now, endpoint.out);
}

std::shared_ptr<ChainCall> new_call(const ChainContext& context) {
	return std::make_shared<ChainCall>(context, portus::ChainCallTiming{ 1000, 60000, 2000 }, 0);
}

ChainContext context(std::string chain) {
	ChainContext out;
	out.chain = std::move(chain);
	return out;
}

}

TEST(chain_duplex_both_call, "chain_duplex: 両端が同じ番号で同時に呼び合い、pending と push が混ざらない") {
	Endpoint a("concordia");
	Endpoint b("excubitor");
	const auto from_a = new_call(context("c-a"));
	const auto from_b = new_call(context("c-b"));
	CHECK_EQ(a.call(from_a), b.call(from_b));
	exchange(a, b, 0);
	for (Endpoint* end : { &a, &b }) CHECK_EQ(end->host.tree(end->accepted.at(0))->start("1", 0), ChainChange::ok);
	a.host.poll(1000, a.out);
	b.host.poll(1000, b.out);
	exchange(a, b, 1000);
	CHECK(from_a->root() && from_b->root() && !from_a->finished() && !from_b->finished());
	complete(a, a.accepted[0], 2000);
	exchange(a, b, 2000);
	CHECK(from_b->finished() && !from_a->finished());
	complete(b, b.accepted[0], 3000);
	exchange(a, b, 3000);
	CHECK_EQ(from_a->data()->at("by").as_string(), "excubitor");
	CHECK_EQ(from_b->data()->at("by").as_string(), "concordia");
}

TEST(chain_duplex_calls_back, "chain_duplex: 呼ばれた側が同じチェーンの中で、同じ接続の上から呼び返せる") {
	Endpoint a("concordia");
	Endpoint b("excubitor");
	const auto outer = new_call(context("c-1"));
	(void)a.call(outer);
	exchange(a, b, 0);
	const ChainKey served = b.accepted.at(0);
	auto& tree = *b.host.tree(served);
	CHECK_EQ(tree.start("1", 0), ChainChange::ok);
	portus::UnitSpec ask;
	ask.name = "ask-back";
	ask.start = true;
	ask.req = portus::UnitRequest{ "concordia", "Confirm", Json::object() };
	ask.call_unit_limit = 4;
	const auto unit = tree.add("1", ask, 0).unit;
	const auto inner = new_call(*b.host.child_context(served, unit, 0));
	(void)b.call(inner);
	exchange(a, b, 0);
	CHECK(a.accepted.at(0) == (ChainKey{ "excubitor", "c-1", "1.1" }));
	CHECK_EQ(a.host.tree(a.accepted[0])->start("1.1", 1), ChainChange::ok);
	complete(a, a.accepted[0], 1);
	exchange(a, b, 1);
	CHECK(inner->finished());
	portus::ChainEnvelope answer{ "c-1", "1.1", inner->root()->seq, inner->state(), inner->data(), { *inner->root() } };
	CHECK_EQ(tree.observe(unit, answer, portus::keep_chain_outline, 2), ChainChange::ok);
	complete(b, served, 2);
	exchange(a, b, 2);
	CHECK_EQ(outer->state(), ChainState::succeeded);
	CHECK_EQ(outer->units().at("1.1").status, portus::UnitStatus::succeeded);
	CHECK_EQ(a.inbox.waiting() + b.inbox.waiting(), 0u);
}

TEST(chain_duplex_disconnect, "chain_duplex: 切れたら、両端がそれぞれ自分の呼び出しだけを読み直す") {
	Endpoint a("concordia");
	Endpoint b("excubitor");
	const auto from_a = new_call(context("c-a"));
	const auto from_b = new_call(context("c-b"));
	(void)a.call(from_a);
	(void)b.call(from_b);
	exchange(a, b, 0);
	for (Endpoint* end : { &a, &b }) end->host.drop_connection(kConnection);
	CHECK(a.inbox.on_disconnect() == std::vector<std::shared_ptr<ChainCall>>{ from_a });
	CHECK(b.inbox.on_disconnect() == std::vector<std::shared_ptr<ChainCall>>{ from_b });
	CHECK_EQ(a.host.active() + b.host.active(), 2u);	//受けた仕事は続く
}

TEST(chain_inbox_waits_for, "chain_duplex: 届いた答えを、解析する前に、チェーンかほかの要求かで振り分けられる") {
	ChainInbox inbox;
	const auto call = new_call(context("c-1"));
	const auto chained = inbox.open(call);
	const auto plain = inbox.open_plain();
	CHECK(inbox.waits_for(chained) == ChainInbox::Waits::chain);
	CHECK(inbox.waits_for(plain) == ChainInbox::Waits::plain);
	CHECK(inbox.waits_for(plain + 1) == ChainInbox::Waits::nothing);
	inbox.close_plain(plain);
	CHECK(inbox.waits_for(plain) == ChainInbox::Waits::nothing);
	CHECK(portus::service_frame_side(ServiceFrameKind::request) == ServiceFrameSide::callee);
	CHECK(portus::service_frame_side(ServiceFrameKind::error) == ServiceFrameSide::caller);
	CHECK(portus::service_frame_side(ServiceFrameKind::ping) == ServiceFrameSide::link);
}
