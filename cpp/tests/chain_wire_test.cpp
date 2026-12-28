// Domain: service-chain
//台帳から待っている呼び出しまでを、分割したフレームのバイト列でつなぐ。届け先を何度も移し、少ない番号を使い回しても、前の用途の続きが混ざらない
#include <deque>
#include <iterator>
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
using portus::ChainInbox;
using portus::ChainKey;
using portus::Json;
using portus::ServiceFrameKind;

namespace {

constexpr std::uint64_t kConnection = 1;
constexpr std::size_t kFreeIds = 14;	//使ってよい番号の数。残りは、ほかの要求で埋めておく
constexpr std::size_t kChains = 6;

class Wire {
public:
	//overtakes なら、呼ばれた側が送る順を守らず、応答がほかの番号の送りかけの push を追い越す
	Wire(unsigned seed, bool overtakes) : random_(seed), overtakes_(overtakes), inbox_([this](std::uint16_t id) { return reassembler_.assembling(ServiceFrameKind::push, id); }) {
		for (std::size_t i = 0; i < 65535 - kFreeIds; ++i) (void)inbox_.open_plain();
		occupied_ = inbox_.waiting();
	}

	//チェーンを始めては終える。すべて終わり、番号が全部戻る
	void run() {
		for (int step = 0; step < 3000; ++step) {
			const auto choice = random_() % 100;
			if (choice >= 40 || line_.size() > (overtakes_ ? 7u : 30u)) deliver_one();
			else if (choice < 10) start();
			else if (choice < 25) work();
			else read_again();
			host_.poll(++now_, out_);
			send();
		}
		while (!live_.empty() || !line_.empty()) {
			if (line_.empty()) work();
			else deliver_one();
			host_.poll(now_ += 300, out_);
			send();
		}
		CHECK(done_ > 2 * kFreeIds);
		CHECK(moved_ > kFreeIds);
		CHECK_EQ(inbox_.waiting(), occupied_);
		CHECK_EQ(overtaken_ > 0, overtakes_);
	}

private:
	struct Live {
		ChainKey key;
		std::shared_ptr<ChainCall> call;
	};

	void start() {
		if (live_.size() >= kChains) return;
		portus::ChainContext context;
		context.chain = "c-" + std::to_string(++started_);
		context.unit_limit = 200;
		portus::ChainOperation operation;
		operation.operation = 0x7001;
		operation.root_name = "work";
		operation.timeout_ms = 100000000;
		operation.wait_ms = 1;
		operation.read_only = true;
		const auto call = std::make_shared<ChainCall>(context, portus::ChainCallTiming{ 1, 100000000, 2000 }, now_);
		const auto id = inbox_.open(call);
		if (id == 0) return;
		const auto admitted = host_.accept({ "concordia", "" }, operation, context, std::string(64, 'a'), { kConnection, id }, now_, out_);
		CHECK(admitted.kind == portus::ChainAdmission::Kind::started);
		live_.push_back({ { "concordia", context.chain, "1" }, call });
		auto& tree = *host_.tree(live_.back().key);
		CHECK_EQ(tree.start("1", now_), ChainChange::ok);
		host_.flush(live_.back().key, now_, out_);
	}

	//分割の要る大きさの結果を持つ単位を足すか、終える
	void work() {
		if (live_.empty()) return;
		const Live& live = live_[random_() % live_.size()];
		auto& tree = *host_.tree(live.key);
		if (tree.finished()) return;
		if (random_() % 6 == 0) {
			CHECK_EQ(tree.set_data(Json::object({ { "chain", live.key.chain } }), now_), ChainChange::ok);
			CHECK_EQ(tree.finish("1", now_), ChainChange::ok);
		} else {
			portus::UnitSpec spec;
			spec.name = "part";
			spec.start = true;
			const auto unit = tree.add("1", spec, now_).unit;
			CHECK_EQ(tree.set_result(unit, Json::object({ { "text", std::string(random_() % 4000, 'x') } })), ChainChange::ok);
			CHECK_EQ(tree.finish(unit, now_), ChainChange::ok);
		}
		host_.flush(live.key, now_, out_);
	}

	void read_again() {
		if (live_.empty()) return;
		const auto call = live_[random_() % live_.size()].call;
		if (call->finished()) return;
		const auto id = inbox_.open_read(call);
		if (id == 0) return;
		CHECK(!host_.read({ "concordia", "" }, call->read_request(), { kConnection, id }, now_, out_));
		++moved_;
	}

	struct Sent {
		std::uint16_t id;
		std::size_t message;	//同じ論理メッセージのチャンクは同じ値
		std::string wire;
	};

	//線に残っているのが、ほかの番号への、送りかけの 1 件の続きだけか
	bool half_sent_push_only(std::uint16_t id) const {
		return !line_.empty() && line_.front().id != id && line_.front().message == line_.back().message && reassembler_.assembling(ServiceFrameKind::push, line_.front().id);
	}

	//frames を、書いてある順に 1 つずつ送り切る
	void send() {
		for (const auto& frame : out_.frames) {
			const auto wires = portus::encode_service_message(frame.kind, static_cast<std::uint16_t>(frame.to.request_id), frame.body, frame.end_stream, portus::kServiceBudgetMin);
			const auto id = static_cast<std::uint16_t>(frame.to.request_id);
			++messages_;
			auto at = line_.end();
			if (overtakes_ && frame.kind == ServiceFrameKind::response && half_sent_push_only(id)) {
				at = line_.begin();
				++overtaken_;
			}
			for (const std::string& wire : wires.value()) at = std::next(line_.insert(at, { id, messages_, wire }));
		}
		out_ = {};
	}

	//物理フレームを 1 つだけ届ける。論理メッセージの途中で、呼ぶ側が別のことをする
	void deliver_one() {
		if (line_.empty()) return;
		reader_.append(line_.front().wire);
		line_.pop_front();
		const auto message = reassembler_.push(reader_.next().value());
		CHECK(!reader_.failed() && !reassembler_.failed());
		if (!message) return;
		CHECK(inbox_.waits_for(message->request_id) == ChainInbox::Waits::chain);
		const auto envelope = portus::parse_chain_envelope(portus::cbor_decode(message->body).value.value()).value.value();
		const auto received = message->kind == ServiceFrameKind::response ? inbox_.on_response(message->request_id, envelope, now_) : inbox_.on_push(message->request_id, envelope, now_);
		CHECK(received.verdict != ChainInbox::Verdict::broken);
		CHECK_EQ(received.call->context().chain, envelope.chain);	//番号が、前に使ったチェーンのものではない
		done_ += std::erase_if(live_, [](const Live& live) { return live.call->finished(); });
	}

	std::mt19937 random_;
	bool overtakes_;
	portus::ServiceFrameReader reader_;
	portus::ServiceFrameReassembler reassembler_;
	ChainInbox inbox_;
	ChainHost host_;
	portus::ChainHostOutput out_;
	std::vector<Live> live_;
	std::deque<Sent> line_;
	std::int64_t now_ = 0;
	std::size_t occupied_ = 0;
	std::size_t started_ = 0;
	std::size_t done_ = 0;
	std::size_t moved_ = 0;
	std::size_t messages_ = 0;
	std::size_t overtaken_ = 0;
};

}

TEST(chain_wire_reuses_ids, "chain_wire: 届け先を移しながら 14 個の番号を使い回しても、分割した前の push が別のチェーンへ届かない") {
	for (unsigned seed = 1; seed <= 2; ++seed) Wire(seed, seed % 2 == 0).run();
}
