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
	CHECK(inbox.on_push(99, kDone, 1).verdict == Verdict::ignored);
	CHECK(inbox.on_push(first, envelope(ChainState::pending, 9, {}, "c-82"), 1).verdict == Verdict::ignored);
	CHECK_EQ(inbox.waiting(), 2u);
	const auto received = inbox.on_push(first, kDone, 2);
	CHECK(received.verdict == Verdict::advanced && received.call == one);
	CHECK_EQ(inbox.waiting(), 1u);
	CHECK(inbox.on_push(first, kDone, 3).verdict == Verdict::ignored);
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
