// Domain: service-chain
#include "portus/chain_call.hpp"

#include <memory>
#include <string>

#include "test.hpp"

using portus::ChainCall;
using portus::ChainCallTiming;
using portus::ChainContext;
using portus::ChainEnvelope;
using portus::ChainInbox;
using portus::ServiceFrameKind;
using portus::ChainState;
using portus::ChainUnit;
using portus::Json;
using portus::UnitStatus;
using Verdict = ChainInbox::Verdict;

namespace {

ChainContext context(std::string chain = "c-81") {
	ChainContext out;
	out.chain = std::move(chain);
	return out;
}

ChainUnit row(std::string unit, UnitStatus status, std::uint64_t seq) {
	ChainUnit out;
	out.unit = std::move(unit);
	out.name = "work";
	out.status = status;
	out.seq = seq;
	return out;
}

ChainEnvelope envelope(ChainState state, std::uint64_t seq, std::vector<ChainUnit> trace, std::string chain = "c-81") {
	ChainEnvelope out{ std::move(chain), "1", seq, state, {}, std::move(trace) };
	if (state == ChainState::succeeded) out.data = Json::object({ { "ok", true } });
	return out;
}

std::shared_ptr<ChainCall> call(std::string chain = "c-81") {
	return std::make_shared<ChainCall>(context(std::move(chain)), ChainCallTiming{ 1000, 60000, 2000, 4096 }, 0);
}

const ChainEnvelope kPending = envelope(ChainState::pending, 2, { row("1", UnitStatus::running, 1), row("1.1", UnitStatus::running, 2) });
const ChainEnvelope kDone = envelope(ChainState::succeeded, 4, { row("1.1", UnitStatus::succeeded, 3), row("1", UnitStatus::succeeded, 4) });

}

TEST(chain_call_merges, "chain_call: 封筒を重ねて今の姿にし、古い行と同じ封筒は変えない") {
	const auto one = call();
	CHECK_EQ(one->apply(kPending, 100), ChainCall::Applied::advanced);
	CHECK_EQ(one->read_request().after_seq, 2u);
	CHECK_EQ(one->apply(kPending, 100), ChainCall::Applied::nothing_new);
	CHECK_EQ(one->apply(envelope(ChainState::pending, 9, {}, "c-82"), 100), ChainCall::Applied::other_chain);
	CHECK_EQ(one->apply(kDone, 200), ChainCall::Applied::advanced);
	CHECK(one->finished() && one->state() == ChainState::succeeded && one->data()->at("ok").as_bool());
	CHECK_EQ(one->units().at("1.1").status, UnitStatus::succeeded);
	CHECK_EQ(one->root()->seq, 4u);
	CHECK_EQ(one->apply(kPending, 300), ChainCall::Applied::nothing_new);	//追い越された古い封筒
	CHECK_EQ(one->apply(envelope(ChainState::pending, 9, { row("1.1", UnitStatus::running, 9) }), 300), ChainCall::Applied::broken);
	CHECK_EQ(one->apply(envelope(ChainState::timed_out, 9, {}), 300), ChainCall::Applied::broken);
}

TEST(chain_call_times, "chain_call: 規定時間と期限に通信の分を足しても来なければ、確かめる時刻になる") {
	const auto one = call();
	CHECK_EQ(one->check_due().value(), 3000);
	one->read_sent(3000);
	CHECK_EQ(one->check_due().value(), 5000);
	CHECK_EQ(one->apply(kPending, 3100), ChainCall::Applied::advanced);
	CHECK_EQ(one->check_due().value(), 62000);
	CHECK_EQ(one->apply(envelope(ChainState::pending, 2, {}), 70000), ChainCall::Applied::nothing_new);
	CHECK_EQ(one->check_due().value(), 72000);
	CHECK_EQ(one->apply(kDone, 71000), ChainCall::Applied::advanced);
	CHECK(!one->check_due().has_value());
}

TEST(chain_call_revoked_notice, "chain_call: subject-revoked の知らせの seq は使わず、その前に受け取った番号から読み直す") {
	const auto one = call();
	CHECK_EQ(one->apply(kPending, 100), ChainCall::Applied::advanced);
	ChainUnit root = row("1", UnitStatus::failed, 8);
	root.error = portus::ChainProblem{ "subject-revoked", false, {} };
	root.effect = portus::UnitEffect::none;
	CHECK_EQ(one->apply(envelope(ChainState::failed, 8, { root }), 200), ChainCall::Applied::advanced);
	CHECK(one->finished());
	CHECK_EQ(one->read_request().after_seq, 2u);
	CHECK_EQ(one->apply(envelope(ChainState::failed, 8, { row("1.1", UnitStatus::succeeded, 6), root }), 300), ChainCall::Applied::advanced);
	CHECK_EQ(one->units().at("1.1").status, UnitStatus::succeeded);
}

TEST(chain_inbox_ids, "chain_call: pending で答えられた番号は、終端の push まで使い回さない") {
	ChainInbox inbox;
	const auto one = call();
	const auto two = call("c-82");
	const auto first = inbox.open(one);
	const auto second = inbox.open(two);
	CHECK(first != second);
	CHECK(inbox.on_push(first, kPending, 1).verdict == Verdict::ignored);	//まだ答えていない番号の push は捨てる
	CHECK(inbox.on_response(first, kPending, 1).verdict == Verdict::advanced);
	CHECK(inbox.on_response(first, kPending, 1).verdict == Verdict::broken);	//応答は 1 つだけ
	CHECK(inbox.on_push(99, kDone, 1).verdict == Verdict::broken);	//出していない番号
	CHECK(inbox.on_push(first, envelope(ChainState::pending, 9, {}, "c-82"), 1).verdict == Verdict::ignored);
	CHECK_EQ(inbox.waiting(), 2u);
	const auto received = inbox.on_push(first, kDone, 2);
	CHECK(received.verdict == Verdict::advanced && received.call == one);
	CHECK_EQ(inbox.waiting(), 1u);
	CHECK(inbox.on_push(first, kDone, 3).verdict == Verdict::broken);	//終端を受け取った番号
	CHECK(inbox.on_response(second, kDone, 3).verdict == Verdict::broken);	//別のチェーンの封筒
	CHECK(inbox.on_response(1234, kDone, 3).verdict == Verdict::broken);
	const auto error = inbox.on_error(second);
	CHECK(error.verdict == Verdict::advanced && error.call == two);
	CHECK_EQ(inbox.waiting(), 0u);
	const auto plain = inbox.open_plain();
	CHECK(inbox.on_response(plain, kDone, 3).verdict == Verdict::broken);
	inbox.close_plain(plain);
	CHECK_EQ(inbox.waiting(), 0u);
}

TEST(chain_inbox_moved, "chain_call: 届け先を移したら、両方の応答を受け取った時点で元の番号を使い終わる") {
	for (const bool original_first : { true, false }) {
		ChainInbox inbox;
		const auto one = call();
		const auto original = inbox.open(one);
		const auto read = inbox.open_read(one);
		CHECK(inbox.on_response(original_first ? original : read, kPending, 1).verdict == Verdict::advanced);
		CHECK_EQ(inbox.waiting(), 2u);
		CHECK(inbox.on_response(original_first ? read : original, kPending, 1).verdict == Verdict::ignored);	//新しい行は無い
		CHECK_EQ(inbox.waiting(), 1u);
		CHECK(inbox.on_push(read, kDone, 2).verdict == Verdict::advanced);
		CHECK_EQ(inbox.waiting(), 0u);
	}
}

TEST(chain_inbox_moved_while_assembling, "chain_call: 元の番号の push が再構築の途中なら、受け切るまで放さない") {
	std::uint16_t busy = 0;
	ChainInbox inbox([&](std::uint16_t id) { return id == busy; });
	const auto one = call();
	const auto original = inbox.open(one);
	CHECK(inbox.on_response(original, kPending, 1).verdict == Verdict::advanced);
	busy = original;
	const auto read = inbox.open_read(one);
	CHECK(inbox.on_response(read, kPending, 1).verdict == Verdict::ignored);
	CHECK_EQ(inbox.waiting(), 2u);
	busy = 0;
	CHECK(inbox.on_push(original, envelope(ChainState::pending, 3, { row("1.1", UnitStatus::running, 3) }), 2).verdict == Verdict::advanced);
	CHECK_EQ(inbox.waiting(), 1u);
	CHECK(inbox.on_push(original, kDone, 2).verdict == Verdict::broken);
	CHECK(inbox.on_push(read, kDone, 3).verdict == Verdict::advanced);
	CHECK_EQ(inbox.waiting(), 0u);
}

TEST(chain_inbox_numbers, "chain_call: 番号は 1〜65535 を巡回し、使用中を飛ばし、空きが無ければ 0 を返す") {
	ChainInbox inbox;
	const auto kept = inbox.open(call());
	CHECK_EQ(kept, 1u);
	for (int i = 2; i <= 65535; ++i) {
		const auto id = inbox.open_plain();
		CHECK_EQ(id, static_cast<std::uint16_t>(i));
		inbox.close_plain(id);
	}
	CHECK_EQ(inbox.open_plain(), 2u);	//0 と、使用中の 1 を飛ばす
	for (int i = 3; i <= 65535; ++i) CHECK(inbox.open_plain() != 0);
	CHECK_EQ(inbox.open_plain(), 0u);
	CHECK_EQ(inbox.waiting(), 65535u);
	inbox.close_plain(300);
	CHECK_EQ(inbox.open_plain(), 300u);
}

TEST(chain_inbox_given_up, "chain_call: 待つのをやめた番号は、届いた物を捨て、終端が届くまで使い回さない") {
	ChainInbox inbox;
	const auto one = call();
	const auto chained = inbox.open(one);
	const auto plain = inbox.open_plain();
	const auto failed = inbox.open_plain();
	for (const auto id : { chained, plain, failed }) {
		inbox.give_up(id);
		CHECK(inbox.waits_for(id) == ChainInbox::Waits::given_up);
	}
	CHECK(inbox.on_response(chained, kPending, 1).verdict == Verdict::broken);
	CHECK(inbox.on_given_up(chained, ServiceFrameKind::response, false) == Verdict::ignored);
	CHECK(inbox.on_given_up(chained, ServiceFrameKind::push, false) == Verdict::ignored);
	CHECK_EQ(inbox.waiting(), 3u);
	CHECK(inbox.on_given_up(chained, ServiceFrameKind::push, true) == Verdict::ignored);
	CHECK(inbox.on_given_up(chained, ServiceFrameKind::push, true) == Verdict::broken);
	CHECK(inbox.on_given_up(plain, ServiceFrameKind::response, true) == Verdict::ignored);
	CHECK(inbox.on_given_up(failed, ServiceFrameKind::error, true) == Verdict::ignored);
	CHECK(inbox.waits_for(plain) == ChainInbox::Waits::nothing);
	CHECK_EQ(inbox.waiting(), 0u);
	CHECK(inbox.on_disconnect().empty());
}

TEST(chain_inbox_disconnect, "chain_call: 切れたら、終わっていないチェーンを 1 度ずつ返す") {
	ChainInbox inbox;
	const auto one = call();
	const auto two = call("c-82");
	(void)inbox.open(one);
	(void)inbox.open(one);
	const auto last = inbox.open(two);
	CHECK(inbox.on_response(last, envelope(ChainState::succeeded, 4, kDone.trace, "c-82"), 1).verdict == Verdict::advanced);
	const auto left = inbox.on_disconnect();
	CHECK(left.size() == 1 && left[0] == one);
	CHECK_EQ(inbox.waiting(), 0u);
}

TEST(chain_call_bounds, "chain_call: 渡した unitLimit と、値の合計の上限を超える相手を誤りとして扱う") {
	ChainContext small = context();
	small.unit_limit = 2;
	ChainCall one(small, ChainCallTiming{ 1000, 60000, 2000, 100 }, 0);
	CHECK_EQ(one.apply(kPending, 1), ChainCall::Applied::advanced);
	CHECK_EQ(one.apply(envelope(ChainState::pending, 3, { row("1.2", UnitStatus::running, 3) }), 1), ChainCall::Applied::broken);
	ChainCall two(context(), ChainCallTiming{ 1000, 60000, 2000, 100 }, 0);
	ChainUnit large = row("1.1", UnitStatus::running, 1);
	large.result = Json::object({ { "x", std::string(200, 'x') } });
	CHECK_EQ(two.apply(envelope(ChainState::pending, 1, { large }), 1), ChainCall::Applied::broken);
}
