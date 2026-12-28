// Domain: service-chain
//受付台帳と呼ぶ側をつないで無作為に動かし、どこで切れても最後に同じ姿になることを確かめる。種は固定
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "portus/cbor.hpp"
#include "portus/chain_call.hpp"
#include "portus/chain_host.hpp"
#include "test.hpp"

using portus::ChainCall;
using portus::ChainChange;
using portus::ChainHost;
using portus::ChainHostOutput;
using portus::ChainInbox;
using portus::ChainKey;
using portus::ChainState;
using portus::Json;
using portus::ServiceFrameKind;
using portus::UnitEffect;
using portus::UnitStatus;

namespace {

class Scenario {
public:
	explicit Scenario(unsigned seed) : random_(seed), host_(options()) {
		operation_.root_name = "root";
		operation_.timeout_ms = 20000;
		operation_.read_only = true;
		operation_.cancellable = true;
		operation_.durable = seed % 2 == 0;
		context_.chain = "c-1";
		context_.unit_limit = 40;
		call_ = std::make_shared<ChainCall>(context_, portus::ChainCallTiming{ 1000, 20000, 2000 }, 0);
		const auto id = inbox_.open(call_);
		CHECK(host_.accept(peer_, operation_, context_, std::string(64, 'd'), { connection_, id }, 0, out_).kind == portus::ChainAdmission::Kind::started);
		CHECK_EQ(host_.tree(key_)->start("1", 0), ChainChange::ok);
	}

	void run() {
		for (int step = 0; step < 400 && !(call_->finished() && inbox_.waiting() == 0); ++step) {
			now_ += pick(120);
			act();
			host_.flush(key_, now_, out_);
			host_.poll(now_, out_);
			CHECK(!host_.next_due() || *host_.next_due() > now_);	//時刻が過去に残らない
			save(pick(3) == 0);
			deliver();
			check_tree();
		}
		if (blocked_) host_.set_writable(connection_, true, now_, out_);
		for (int i = 0; i < 3; ++i) save(true);
		deliver();
		check_same();
	}

private:
	static portus::ChainHostOptions options() {
		portus::ChainHostOptions out;
		out.max_body_bytes = 1200;	//分割が起きる大きさ
		return out;
	}

	int pick(int most) { return static_cast<int>(random_() % static_cast<unsigned>(most)); }

	std::string pick_unit() {
		const auto trace = host_.tree(key_)->envelope().trace;
		return trace[static_cast<std::size_t>(pick(static_cast<int>(trace.size())))].unit;
	}

	//保存は、始めてから何手か後に終わる
	void save(bool completes) {
		if (saving_ && completes) {
			const auto seq = *saving_;
			saving_.reset();
			host_.saved(key_, seq, now_, out_);
		}
		if (!saving_ && !out_.save.empty()) saving_ = host_.record(key_)->envelope.seq;
		out_.save.clear();
	}

	void act() {
		auto& tree = *host_.tree(key_);
		const std::string unit = pick_unit();
		switch (pick(16)) {
		case 0:
		case 1:
		case 2:
		case 3: add(tree, unit); break;
		case 4: (void)tree.set_result(unit, Json::object({ { "text", std::string(static_cast<std::size_t>(pick(200)), 'x') } })); break;
		case 5: (void)tree.fail(unit, portus::ChainProblem{ "broken", false, {} }, UnitEffect::none, now_); break;
		case 6:
		case 7:
		case 8:
		case 9: (void)tree.finish(unit, now_); break;
		case 10: (void)tree.set_data(Json::object({ { "n", pick(1000) } }), now_); break;
		case 11: reconnect(); break;
		case 12: toggle_reader(); break;
		case 13: read_again(); break;
		case 14:
			if (pick(12) == 0) (void)host_.cancel(peer_, { "c-1", "1", "x", "stop" }, now_, out_);
			break;
		default:
			for (const auto& ready : tree.take_ready()) CHECK_EQ(tree.start(ready, now_), ChainChange::ok);
			for (const auto& stop : tree.take_stops()) (void)tree.confirm_cancelled(stop, UnitEffect::none, now_);
		}
	}

	void add(portus::ChainTree& tree, const std::string& parent) {
		portus::UnitSpec spec;
		spec.name = "work";
		spec.required = pick(3) != 0;
		spec.start = pick(2) == 0;
		spec.stop_siblings_on_failure = pick(4) == 0;
		const std::string sibling = pick_unit();
		if (pick(2) == 0 && portus::chain_unit_parent(sibling) == parent) spec.after = sibling;
		const auto before = tree.unit_count();
		const auto added = tree.add(parent, spec, now_);
		CHECK_EQ(tree.unit_count(), before + (added.change == ChainChange::ok ? 1 : 0));
	}

	void reconnect() {
		host_.drop_connection(connection_);
		out_.frames.clear();	//届く前に切れた
		++connection_;
		blocked_ = false;
		for (const auto& call : inbox_.on_disconnect()) send_read(call);
	}

	void toggle_reader() {
		blocked_ = !blocked_;
		host_.set_writable(connection_, !blocked_, now_, out_);
	}

	void read_again() {
		if (!call_->finished()) send_read(call_);
	}

	void send_read(const std::shared_ptr<ChainCall>& call) {
		const auto id = inbox_.open_read(call);
		//答えを待つ要求が多すぎるときだけ断られる
		const auto error = host_.read(peer_, call->read_request(), { connection_, id }, now_, out_);
		if (!error) return;
		CHECK(*error == portus::ChainError::busy);
		CHECK(inbox_.on_error(id).read);
	}

	void deliver() {
		for (const auto& frame : out_.frames) {
			CHECK_EQ(frame.to.connection, connection_);
			CHECK(frame.body.size() <= options().max_body_bytes);
			const auto parsed = portus::parse_chain_envelope(*portus::cbor_decode(frame.body).value);
			CHECK_EQ(parsed.problem, "");
			if (!parsed.value) continue;
			CHECK_EQ(frame.end_stream, parsed.value->state != ChainState::pending);
			const auto id = static_cast<std::uint16_t>(frame.to.request_id);
			const auto received = frame.kind == ServiceFrameKind::response ? inbox_.on_response(id, *parsed.value, now_)
																		   : inbox_.on_push(id, *parsed.value, now_);
			CHECK(received.verdict != ChainInbox::Verdict::broken);
			//push は、待っている番号にだけ届く
			if (frame.kind == ServiceFrameKind::push) CHECK(received.call == call_);
		}
		out_.frames.clear();
		out_.released.clear();
		out_.check.clear();
	}

	void check_tree() {
		const auto& tree = *host_.tree(key_);
		for (const auto& row : tree.envelope().trace) {
			if (row.unit == "1" || !portus::is_terminal(tree.find(portus::chain_unit_parent(row.unit))->status)) continue;
			CHECK(portus::is_terminal(row.status));
		}
	}

	void check_same() {
		const auto& tree = *host_.tree(key_);
		CHECK(tree.finished());
		CHECK_EQ(call_->state(), tree.state());
		CHECK_EQ(call_->units().size(), tree.unit_count());
		for (const auto& row : tree.envelope().trace) {
			const auto found = call_->units().find(row.unit);
			CHECK(found != call_->units().end() && found->second == row);
		}
		CHECK(call_->data() == tree.envelope().data);
	}

	std::mt19937 random_;
	ChainHost host_;
	ChainHostOutput out_;
	ChainInbox inbox_;
	portus::ChainPeer peer_{ "concordia", "" };
	portus::ChainOperation operation_;
	portus::ChainContext context_;
	ChainKey key_{ "concordia", "c-1", "1" };
	std::shared_ptr<ChainCall> call_;
	std::uint64_t connection_ = 1;
	std::int64_t now_ = 0;
	bool blocked_ = false;
	std::optional<std::uint64_t> saving_;
};

}

TEST(chain_random, "chain: 無作為な進行・切断・送信待ち・分割・取消・期限の後、呼ぶ側と呼ばれた側の姿が一致する") {
	for (unsigned seed = 1; seed <= 400; ++seed) Scenario(seed).run();
}
