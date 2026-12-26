// Domain: service-chain
#include "portus/chain_host.hpp"

#include <set>
#include <string>
#include <vector>

#include "portus/cbor.hpp"
#include "portus/chain_call.hpp"
#include "test.hpp"

using portus::ChainAdmission;
using portus::ChainChange;
using portus::ChainContext;
using portus::ChainDestination;
using portus::ChainEnvelope;
using portus::ChainError;
using portus::ChainHost;
using portus::ChainHostOptions;
using portus::ChainHostOutput;
using portus::ChainKey;
using portus::ChainOperation;
using portus::ChainPeer;
using portus::ChainState;
using portus::ChainTree;
using portus::Json;
using portus::ServiceFrameKind;
using portus::UnitEffect;
using portus::UnitSpec;

namespace {

const ChainPeer kPeer{ "concordia", "" };
const ChainPeer kUser{ "concordia", "user-1" };
const std::string kDigest(64, 'd');
const std::string kOther(64, '0');
const ChainKey kKey{ "concordia", "c-81", "1" };

ChainOperation operation(bool durable = false) {
	ChainOperation out;
	out.operation = 0x7001;
	out.root_name = "scene-structure";
	out.timeout_ms = 60000;
	out.cancellable = true;
	out.read_only = true;
	out.durable = durable;
	return out;
}

ChainContext context(std::string chain = "c-81") {
	ChainContext out;
	out.chain = std::move(chain);
	return out;
}

ChainDestination to(std::uint64_t connection, std::uint32_t request_id) {
	return ChainDestination{ connection, request_id };
}

UnitSpec running(std::string name) {
	UnitSpec out;
	out.name = std::move(name);
	out.start = true;
	return out;
}

struct Sent {
	std::uint64_t connection;
	std::uint32_t request_id;
	ServiceFrameKind kind;
	ChainEnvelope envelope;
};

//送ったものを取り出し、受け手と同じ検査で読む
std::vector<Sent> take(ChainHostOutput& out) {
	std::vector<Sent> sent;
	for (const auto& frame : out.frames) {
		Sent item{ frame.to.connection, frame.to.request_id, frame.kind, {} };
		if (frame.kind != ServiceFrameKind::error) {
			const auto parsed = portus::parse_chain_envelope(*portus::cbor_decode(frame.body).value);
			CHECK_EQ(parsed.problem, "");
			item.envelope = parsed.value.value_or(ChainEnvelope{});
		}
		sent.push_back(std::move(item));
	}
	out = ChainHostOutput{};
	return sent;
}

//根を始め、単位を 1 つ動かしておく
std::string begin(ChainHost& host, const ChainKey& key = kKey) {
	auto* tree = host.tree(key);
	CHECK(tree != nullptr);
	CHECK_EQ(tree->start(key.call, 0), ChainChange::ok);
	const auto added = tree->add(key.call, running("work"), 0);
	CHECK_EQ(added.change, ChainChange::ok);
	return added.unit;
}

void complete(ChainHost& host, const std::string& unit, std::int64_t now, ChainHostOutput& out, const ChainKey& key = kKey) {
	auto* tree = host.tree(key);
	CHECK_EQ(tree->finish(unit, now), ChainChange::ok);
	CHECK_EQ(tree->set_data(Json::object({ { "scenes", 5 } }), now), ChainChange::ok);
	CHECK_EQ(tree->finish(key.call, now), ChainChange::ok);
	host.flush(key, now, out);
}

bool started(const ChainAdmission& admission) {
	return admission.kind == ChainAdmission::Kind::started;
}

bool refused_with(const ChainAdmission& admission, ChainError error) {
	return admission.kind == ChainAdmission::Kind::refused && admission.error == error;
}

}

TEST(chain_host_answers_in_time, "chain_host: 規定時間内に終われば、終端の封筒を response で一度だけ返す") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	host.flush(kKey, 10, out);
	CHECK(out.frames.empty());
	CHECK_EQ(host.next_due().value(), 1000);
	complete(host, unit, 500, out);
	const auto sent = take(out);
	CHECK_EQ(sent.size(), 1u);
	CHECK(sent[0].kind == ServiceFrameKind::response && sent[0].connection == 1 && sent[0].request_id == 12);
	CHECK_EQ(sent[0].envelope.state, ChainState::succeeded);
	CHECK_EQ(sent[0].envelope.trace.size(), 2u);
	host.poll(5000, out);
	CHECK(out.frames.empty());
	CHECK_EQ(host.active(), 0u);
}

TEST(chain_host_pending_then_push, "chain_host: 規定時間を過ぎたら pending で答え、変わった単位だけを push で送り、終端で終わる") {
	ChainHost host;
	ChainHostOutput out;
	ChainContext ctx = context();
	ctx.wait_ms = 300;	//宣言より短い方を使う
	CHECK(started(host.accept(kPeer, operation(), ctx, kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	host.flush(kKey, 0, out);
	host.poll(299, out);
	CHECK(out.frames.empty());
	host.poll(300, out);
	auto sent = take(out);
	CHECK_EQ(sent.size(), 1u);
	CHECK_EQ(sent[0].envelope.state, ChainState::pending);
	const auto answered = sent[0].envelope.seq;

	//開始だけの変化はまとめる
	auto* tree = host.tree(kKey);
	const auto second = tree->add("1", running("second"), 400).unit;
	host.flush(kKey, 400, out);
	CHECK(out.frames.empty());
	CHECK_EQ(host.next_due().value(), 600);
	host.poll(600, out);
	sent = take(out);
	CHECK(sent.size() == 1 && sent[0].kind == ServiceFrameKind::push && sent[0].request_id == 12);
	CHECK_EQ(sent[0].envelope.trace.size(), 1u);
	CHECK(sent[0].envelope.trace[0].seq > answered);

	//結果と終端は待たせない
	CHECK_EQ(tree->finish(second, 700), ChainChange::ok);
	host.flush(kKey, 700, out);
	CHECK_EQ(take(out).size(), 1u);
	complete(host, unit, 800, out);
	sent = take(out);
	CHECK_EQ(sent.size(), 1u);
	CHECK_EQ(sent[0].envelope.state, ChainState::succeeded);
	CHECK_EQ(sent[0].envelope.data->at("scenes").as_number(), 5);
}

TEST(chain_host_same_request, "chain_host: 同じ要求は一度だけ実行し、今の封筒で答える。内容か利用者が違えば CONFLICT") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	CHECK(host.accept(kPeer, operation(), context(), kDigest, to(1, 13), 10, out).kind == ChainAdmission::Kind::existing);
	auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].request_id == 13 && sent[0].envelope.state == ChainState::pending);
	CHECK(refused_with(host.accept(kPeer, operation(), context(), kOther, to(1, 14), 10, out), ChainError::conflict));
	CHECK(refused_with(host.accept(kUser, operation(), context(), kDigest, to(1, 14), 10, out), ChainError::conflict));
	CHECK(started(host.accept(ChainPeer{ "lictor", "" }, operation(), context(), kDigest, to(2, 1), 10, out)));	//識別は呼び出し元ごと

	//元の要求には一度だけ答えるが、続きは新しい届け先にだけ届く
	host.poll(1010, out);
	CHECK_EQ(take(out).size(), 2u);	//12 と、別のサービスの 1
	complete(host, unit, 1100, out);
	sent = take(out);
	CHECK(sent.size() == 1 && sent[0].request_id == 13 && sent[0].kind == ServiceFrameKind::push);
}

TEST(chain_host_reconnect, "chain_host: 切断しても続け、ReadChain で欠けた行を渡し、以後の push は新しい接続にだけ送る") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	host.poll(1000, out);
	const auto seen = take(out)[0].envelope.seq;
	host.drop_connection(1);
	auto* tree = host.tree(kKey);
	CHECK_EQ(tree->set_result(unit, Json::object({ { "a", 1 } })), ChainChange::ok);
	host.flush(kKey, 1100, out);
	CHECK(out.frames.empty());
	CHECK(!host.read(kPeer, { "c-81", "1", seen }, to(2, 1), 1200, out).has_value());
	auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].connection == 2 && sent[0].kind == ServiceFrameKind::response);
	CHECK(sent[0].envelope.trace.size() == 1 && sent[0].envelope.trace[0].unit == unit);
	complete(host, unit, 1300, out);
	sent = take(out);
	CHECK(sent.size() == 1 && sent[0].connection == 2 && sent[0].kind == ServiceFrameKind::push);
	//終端の後も読める
	CHECK(!host.read(kPeer, { "c-81", "1", 0 }, to(3, 1), 1400, out).has_value());
	sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.state == ChainState::succeeded && sent[0].envelope.trace.size() == 2);
}

TEST(chain_host_read_before_answer, "chain_host: 元の要求の応答より先に ReadChain を受けたら、続きは ReadChain の番号にだけ届く") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	CHECK(!host.read(kPeer, { "c-81", "1", 0 }, to(1, 13), 100, out).has_value());
	CHECK_EQ(take(out)[0].request_id, 13u);
	host.poll(1000, out);
	CHECK_EQ(take(out)[0].request_id, 12u);
	complete(host, unit, 1100, out);
	const auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].request_id == 13);
}

TEST(chain_host_hides_others, "chain_host: 別のサービスか利用者のチェーンは、無いものと見分けられない") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kUser, operation(), context(), kDigest, to(1, 12), 0, out)));
	CHECK(host.read(ChainPeer{ "lictor", "user-1" }, { "c-81", "1", 0 }, to(2, 1), 1, out) == ChainError::not_found);
	CHECK(host.read(ChainPeer{ "concordia", "user-2" }, { "c-81", "1", 0 }, to(2, 1), 1, out) == ChainError::not_found);
	CHECK(host.read(kPeer, { "c-81", "1", 0 }, to(2, 1), 1, out) == ChainError::not_found);
	CHECK(host.read(kUser, { "c-82", "1", 0 }, to(2, 1), 1, out) == ChainError::not_found);
	CHECK(host.cancel(kPeer, { "c-81", "1", "x", "stop" }, 1, out).error == ChainError::not_found);
	CHECK(out.frames.empty());
}

TEST(chain_host_refusals, "chain_host: 過ぎた期限・収まらない深さと数・同時に進める数の上限で断り、記録を残さない") {
	ChainHostOptions options;
	options.max_active_per_service = 1;
	ChainHost host(options);
	ChainHostOutput out;
	ChainContext late = context();
	late.deadline_ms = 100;
	CHECK(refused_with(host.accept(kPeer, operation(), late, kDigest, to(1, 1), 100, out), ChainError::invalid_argument));
	ChainContext deep = context();
	deep.call = "1.1.1.1.1.1.1.1";
	ChainOperation two_levels = operation();
	two_levels.required_depth = 2;
	two_levels.required_units = 2;
	CHECK(refused_with(host.accept(kPeer, two_levels, deep, kDigest, to(1, 1), 0, out), ChainError::limit_exceeded));
	ChainContext narrow = context();
	narrow.unit_limit = 1;
	CHECK(refused_with(host.accept(kPeer, two_levels, narrow, kDigest, to(1, 1), 0, out), ChainError::limit_exceeded));
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 1), 0, out)));
	CHECK(refused_with(host.accept(kPeer, operation(), context("c-82"), kDigest, to(1, 2), 0, out), ChainError::busy));
	CHECK(started(host.accept(ChainPeer{ "lictor", "" }, operation(), context(), kDigest, to(2, 1), 0, out)));
	const auto unit = begin(host);
	complete(host, unit, 1, out);
	CHECK(started(host.accept(kPeer, operation(), context("c-82"), kDigest, to(1, 2), 2, out)));
}

TEST(chain_host_cancel, "chain_host: 取消は一度だけ記録し、終わった後は already-terminal、取り消せない操作は断る") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	auto reply = host.cancel(kPeer, { "c-81", "1", "x1", "stop" }, 10, out);
	CHECK(!reply.error && reply.reply.disposition == portus::CancelDisposition::requested && reply.reply.state == ChainState::pending);
	CHECK(out.check.size() == 1 && out.check[0] == kKey);
	auto* tree = host.tree(kKey);
	CHECK(tree->take_stops() == (std::vector<std::string>{ unit, "1" }));
	CHECK(host.cancel(kPeer, { "c-81", "1", "x2", "stop" }, 11, out).reply.disposition == portus::CancelDisposition::already_requested);
	CHECK_EQ(tree->confirm_cancelled(unit, UnitEffect::none, 20), ChainChange::ok);
	CHECK_EQ(tree->confirm_cancelled("1", UnitEffect::none, 20), ChainChange::ok);
	host.flush(kKey, 20, out);
	const auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.state == ChainState::cancelled);
	CHECK(host.cancel(kPeer, { "c-81", "1", "x3", "stop" }, 30, out).reply.disposition == portus::CancelDisposition::already_terminal);

	ChainOperation fixed = operation();
	fixed.cancellable = false;
	CHECK(started(host.accept(kPeer, fixed, context("c-82"), kDigest, to(1, 13), 30, out)));
	CHECK(host.cancel(kPeer, { "c-82", "1", "x", "stop" }, 31, out).error == ChainError::cancel_unsupported);
}

TEST(chain_host_deadline, "chain_host: 完了の期限で timed_out を送り、止める単位を知らせる。宣言と ctx の早い方を使う") {
	ChainHost host;
	ChainHostOutput out;
	ChainContext ctx = context();
	ctx.deadline_ms = 5000;
	CHECK(started(host.accept(kPeer, operation(), ctx, kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	UnitSpec call;
	call.name = "call";
	call.start = true;
	call.req = portus::UnitRequest{ "excubitor", "StartService", Json::object() };
	call.call_unit_limit = 4;
	const auto calling = host.tree(kKey)->add("1", call, 0).unit;
	CHECK(!host.child_context(kKey, unit, 200).has_value());	//呼び出しの単位ではない
	const auto child = host.child_context(kKey, calling, 200);
	CHECK(child && child->deadline_ms == 4000 && child->wait_ms == 800 && child->call == calling && child->unit_limit == 4);
	host.poll(1000, out);
	CHECK_EQ(take(out).size(), 1u);
	CHECK(!host.child_context(kKey, calling, 2000)->wait_ms.has_value());	//答えた後は相手の宣言に任せる
	host.poll(4999, out);
	CHECK(out.frames.empty());
	host.poll(5000, out);
	CHECK_EQ(out.check.size(), 1u);
	const auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.state == ChainState::timed_out);
}

TEST(chain_host_retention, "chain_host: 保持が終わると GONE、24 時間後に記録も消える") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	complete(host, begin(host), 100, out);
	(void)take(out);
	CHECK(host.retained_bytes() > 0);
	host.poll(100 + 3600000 - 1, out);
	CHECK(host.tree(kKey) != nullptr);
	host.poll(100 + 3600000, out);
	CHECK(host.tree(kKey) == nullptr);
	CHECK_EQ(host.retained_bytes(), 0u);
	CHECK(host.read(kPeer, { "c-81", "1", 0 }, to(1, 13), 3700000, out) == ChainError::gone);
	CHECK(refused_with(host.accept(kPeer, operation(), context(), kDigest, to(1, 13), 3700000, out), ChainError::gone));
	host.poll(100 + 86400000, out);
	CHECK(host.read(kPeer, { "c-81", "1", 0 }, to(1, 13), 86400100, out) == ChainError::not_found);
	CHECK(!host.next_due().has_value());
}

TEST(chain_host_split, "chain_host: 一つのフレームに収まらない封筒は、seq の順に分け、最後だけが終端になる") {
	ChainHostOptions options;
	options.max_body_bytes = 2000;
	ChainHost host(options);
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	auto* tree = host.tree(kKey);
	CHECK_EQ(tree->start("1", 0), ChainChange::ok);
	for (int i = 0; i < 12; ++i) {
		const auto unit = tree->add("1", running("detail"), 0).unit;
		CHECK_EQ(tree->set_result(unit, Json::object({ { "text", std::string(400, 'x') } })), ChainChange::ok);
		CHECK_EQ(tree->finish(unit, 1), ChainChange::ok);
	}
	CHECK_EQ(tree->set_data(Json::object({ { "text", std::string(400, 'd') } }), 1), ChainChange::ok);
	CHECK_EQ(tree->finish("1", 1), ChainChange::ok);
	host.flush(kKey, 1, out);
	for (const auto& frame : out.frames) CHECK(frame.body.size() <= options.max_body_bytes);
	const auto sent = take(out);
	CHECK(sent.size() > 3);
	std::uint64_t previous = 0;
	std::set<std::string> units;
	for (std::size_t i = 0; i < sent.size(); ++i) {
		const bool last = i + 1 == sent.size();
		CHECK_EQ(sent[i].kind, i == 0 ? ServiceFrameKind::response : ServiceFrameKind::push);
		CHECK_EQ(sent[i].envelope.state, last ? ChainState::succeeded : ChainState::pending);
		CHECK_EQ(sent[i].envelope.data.has_value(), last);
		CHECK_EQ(sent[i].envelope.seq, sent[i].envelope.trace.back().seq);
		CHECK(sent[i].envelope.seq > previous);
		previous = sent[i].envelope.seq;
		for (const auto& row : sent[i].envelope.trace) units.insert(row.unit);
	}
	CHECK_EQ(units.size(), 13u);
	//2 つ目の後で切れたら、その seq から残りを受け取れる
	CHECK(!host.read(kPeer, { "c-81", "1", sent[1].envelope.seq }, to(2, 1), 2, out).has_value());
	const auto rest = take(out);
	CHECK_EQ(rest.size(), sent.size() - 2);
	CHECK(rest.back().envelope == sent.back().envelope);
}

TEST(chain_host_slow_reader, "chain_host: 送信待ちの間は送らず、最新の行だけにまとめる") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	host.poll(1000, out);
	(void)take(out);
	host.set_writable(1, false, 1000, out);
	auto* tree = host.tree(kKey);
	CHECK_EQ(tree->set_result(unit, Json::object({ { "a", 1 } })), ChainChange::ok);
	host.flush(kKey, 1100, out);
	CHECK_EQ(tree->finish(unit, 1200), ChainChange::ok);
	host.flush(kKey, 1200, out);
	host.poll(3000, out);
	CHECK(out.frames.empty());
	host.set_writable(1, true, 3100, out);
	const auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.trace.size() == 1);
	CHECK_EQ(sent[0].envelope.trace[0].status, portus::UnitStatus::succeeded);
	CHECK(sent[0].envelope.trace[0].result.has_value());
}

TEST(chain_host_revoked, "chain_host: 失効したら以後の結果を送らず、根の行だけで知らせる。ほかの行は認証し直せば読める") {
	bool valid = true;
	ChainHostOptions options;
	options.subject_valid = [&](const std::string& subject) { return subject == "user-1" && valid; };
	ChainHost host(options);
	ChainHostOutput out;
	CHECK(started(host.accept(kUser, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	host.poll(1000, out);
	const auto seen = take(out)[0].envelope.seq;
	valid = false;	//送る直前の確認で気付く
	auto* tree = host.tree(kKey);
	CHECK_EQ(tree->set_result(unit, Json::object({ { "secret", 1 } })), ChainChange::ok);
	host.flush(kKey, 1100, out);
	CHECK(out.frames.empty());
	CHECK_EQ(out.check.size(), 1u);
	CHECK_EQ(tree->finish(unit, 1200), ChainChange::ok);
	CHECK_EQ(tree->confirm_cancelled("1", UnitEffect::none, 1200), ChainChange::ok);
	host.flush(kKey, 1200, out);
	auto sent = take(out);
	CHECK_EQ(sent.size(), 1u);
	CHECK(sent[0].envelope.trace.size() == 1 && sent[0].envelope.trace[0].unit == "1" && !sent[0].envelope.data);
	CHECK_EQ(sent[0].envelope.trace[0].error->kind, "subject-revoked");
	valid = true;
	CHECK(!host.read(kUser, { "c-81", "1", seen }, to(2, 1), 1300, out).has_value());
	sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.trace.size() == 2);

	//終わった後、答える前に失効した
	CHECK(started(host.accept(kUser, operation(), context("c-82"), kDigest, to(1, 13), 2000, out)));
	host.set_writable(1, false, 2000, out);
	complete(host, begin(host, { "concordia", "c-82", "1" }), 2001, out, { "concordia", "c-82", "1" });
	host.revoke_all_subjects(2002, out);
	host.set_writable(1, true, 2003, out);
	CHECK(out.frames.size() == 1 && out.frames[0].kind == ServiceFrameKind::error && out.frames[0].error == ChainError::unauthenticated);
}

TEST(chain_host_resume, "chain_host: 再起動をはさんで続けたチェーンは、続きの番号で終わりまで届く") {
	ChainHostOutput out;
	const auto saved = [&out](ChainHost& host, std::int64_t now_ms) {
		host.saved(kKey, host.record(kKey)->envelope.seq, now_ms, out);
		out.save.clear();
	};
	const std::string digest = portus::chain_request_digest(0x7001, 1, Json::object());
	ChainHost before;
	CHECK(started(before.accept(kPeer, operation(true), context(), digest, to(1, 12), 0, out)));
	const auto unit = begin(before);
	before.flush(kKey, 0, out);
	saved(before, 0);
	const auto record = *before.record(kKey);
	out = {};

	ChainHost host;
	CHECK(host.restore(record, operation(true), 2000, out, portus::ChainRestore::resume));
	CHECK_EQ(host.active(), 1u);
	CHECK(!host.tree(kKey)->finished());
	CHECK(out.save.empty() && out.frames.empty());	//変わったことは無い
	//つなぎ直した相手が、続きを待つ
	CHECK(!host.read(kPeer, { "c-81", "1", record.envelope.seq }, to(2, 1), 2100, out).has_value());
	complete(host, unit, 2200, out);
	saved(host, 2200);
	const auto sent = take(out);
	CHECK(!sent.empty() && sent.back().envelope.state == ChainState::succeeded && sent.back().envelope.seq > record.envelope.seq);
	CHECK_EQ(host.active(), 0u);

	//期限は元の要求のまま
	ChainHost late;
	out = {};
	CHECK(late.restore(record, operation(true), 2000, out, portus::ChainRestore::resume));
	late.poll(record.deadline_ms, out);
	CHECK(late.tree(kKey)->finished());
	CHECK_EQ(late.active(), 0u);

	//取り消した後のものは続けない
	auto cancelled = record;
	cancelled.cancel_id = "x-1";
	ChainHost third;
	CHECK(third.restore(cancelled, operation(true), 2000, out, portus::ChainRestore::resume));
	CHECK(third.tree(kKey)->finished());
	CHECK_EQ(third.active(), 0u);

	//期限を過ぎてから起動したら続けない
	ChainHost overdue;
	CHECK(overdue.restore(record, operation(true), record.deadline_ms, out, portus::ChainRestore::resume));
	CHECK(overdue.tree(kKey)->finished());
	CHECK_EQ(overdue.active(), 0u);
}

TEST(chain_host_rebuild, "chain_host: 作り直して続けたチェーンに単位を足せ、呼んだ側はつなぎ直して終わりまで受け取る") {
	ChainOperation declared = operation(true);
	declared.required_units = 3;
	const auto saved = [](ChainHost& host, std::int64_t now_ms, ChainHostOutput& out) { host.saved(kKey, host.record(kKey)->envelope.seq, now_ms, out); };
	ChainHostOutput out;
	ChainHost before;
	CHECK(started(before.accept(kPeer, declared, context(), kDigest, to(1, 12), 0, out)));
	(void)begin(before);
	before.flush(kKey, 0, out);
	saved(before, 0, out);
	before.poll(1000, out);
	portus::ChainCall call(context(), { 1000, 60000, 2000 }, 0);
	for (const auto& sent : take(out)) CHECK_EQ(call.apply(sent.envelope, 1000), portus::ChainCall::Applied::advanced);
	const auto record = *before.record(kKey);

	//止まっている間に 1 つ目が終わり、次が始まっていた
	const auto build = [](ChainTree& tree) {
		CHECK_EQ(tree.start("1", 0), ChainChange::ok);
		const auto work = tree.add("1", running("work"), 0).unit;
		CHECK_EQ(tree.finish(work, 1500), ChainChange::ok);
		CHECK_EQ(tree.add("1", running("next"), 1500).change, ChainChange::ok);
	};
	ChainHost host;
	CHECK(host.rebuild(record, declared, build, 2000, out));
	CHECK(!host.rebuild(record, declared, build, 2000, out));
	CHECK_EQ(host.active(), 1u);
	CHECK(out.save.size() == 1 && out.frames.empty());
	out = {};
	CHECK(!host.read(kPeer, call.read_request(), to(2, 1), 2000, out).has_value());
	saved(host, 2000, out);
	complete(host, "1.2", 2200, out);
	saved(host, 2200, out);
	for (const auto& sent : take(out)) CHECK(call.apply(sent.envelope, 2200) != portus::ChainCall::Applied::broken);
	CHECK_EQ(call.state(), ChainState::succeeded);
	CHECK_EQ(call.units().size(), 3u);
	CHECK_EQ(host.active(), 0u);

	//止まっている間に全部終わっていてもよい
	ChainHost done;
	out = {};
	CHECK(done.rebuild(record, declared, [&](ChainTree& tree) {
		build(tree);
		CHECK_EQ(tree.finish("1.2", 1600), ChainChange::ok);
		CHECK_EQ(tree.set_data(Json::object(), 1600), ChainChange::ok);
		CHECK_EQ(tree.finish("1", 1600), ChainChange::ok);
	}, 2000, out));
	CHECK_EQ(done.active(), 0u);
	CHECK(done.record(kKey)->finished_at_ms.has_value());

	//続けられないものは偽で、何も残らない。restore で終える
	auto cancelled = record;
	cancelled.cancel_id = "x-1";
	auto personal = record;
	personal.subject = "user-1";
	ChainHost none;
	CHECK(!none.rebuild(cancelled, declared, build, 2000, out));
	CHECK(!none.rebuild(personal, declared, build, 2000, out));
	CHECK(!none.rebuild(record, declared, build, record.deadline_ms, out));
	CHECK(!none.rebuild(*done.record(kKey), declared, build, 2000, out));
	CHECK(!none.rebuild(record, declared, [](ChainTree&) {}, 2000, out));
	CHECK(none.tree(kKey) == nullptr);
	CHECK(none.restore(record, declared, 2000, out));
}

TEST(chain_host_resume_subject, "chain_host: 利用者のいるチェーンは、続けると言っても interrupted で終え、同じ利用者だけが読める") {
	ChainHostOutput out;
	ChainHost before;
	CHECK(started(before.accept(kUser, operation(true), context(), portus::chain_request_digest(0x7001, 1, Json::object()), to(1, 12), 0, out)));
	(void)begin(before);
	before.flush(kKey, 0, out);
	const auto record = *before.record(kKey);
	CHECK_EQ(record.subject, kUser.subject);

	//証明がまた有効になっていても同じ
	portus::ChainHostOptions options;
	options.subject_valid = [](const std::string&) { return true; };
	ChainHost host(options);
	out = {};
	CHECK(host.restore(record, operation(true), 2000, out, portus::ChainRestore::resume));
	CHECK(host.tree(kKey)->finished());
	CHECK_EQ(host.tree(kKey)->find("1")->error->kind, "interrupted");
	CHECK(host.tree(kKey)->take_ready().empty());
	CHECK_EQ(host.active(), 0u);
	host.saved(kKey, host.record(kKey)->envelope.seq, 2000, out);
	out = {};
	CHECK(host.read(kPeer, { "c-81", "1", 0 }, to(2, 1), 2100, out).has_value());
	CHECK(!host.read(kUser, { "c-81", "1", 0 }, to(2, 2), 2100, out).has_value());
	const auto sent = take(out);
	CHECK(!sent.empty() && sent.back().envelope.state == ChainState::failed);
}

TEST(chain_host_durable, "chain_host: durable は保存が済むまで何も送らず、再起動の後は interrupted を続きの番号で返す") {
	ChainHostOutput out;
	std::string stored;
	std::uint64_t sent_seq = 0;
	{
		ChainHost host;
		CHECK(started(host.accept(kPeer, operation(true), context(), portus::chain_request_digest(0x7001, 1, Json::object()), to(1, 12), 0, out)));
		(void)begin(host);
		host.flush(kKey, 0, out);
		host.poll(1000, out);
		CHECK(out.frames.empty());	//受付の記録が済むまで pending で答えない
		CHECK(!out.save.empty() && out.save[0] == kKey);
		out = {};
		const auto record = host.record(kKey);
		stored = to_json(*record).dump();
		host.saved(kKey, record->envelope.seq, 1100, out);
		sent_seq = take(out)[0].envelope.seq;
		CHECK_EQ(sent_seq, record->envelope.seq);
	}
	const auto record = portus::parse_chain_record(Json::parse(stored));
	CHECK_EQ(record.problem, "");
	ChainHost host;
	CHECK(!host.restore(*record.value, ChainOperation{}, 2000, out));	//別の操作
	CHECK(host.restore(*record.value, operation(true), 2000, out));
	CHECK(!host.restore(*record.value, operation(true), 2000, out));
	CHECK_EQ(out.save.size(), 1u);
	host.saved(kKey, host.record(kKey)->envelope.seq, 2000, out);
	out = {};
	CHECK(!host.read(kPeer, { "c-81", "1", sent_seq }, to(2, 1), 2100, out).has_value());
	const auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.state == ChainState::failed && sent[0].envelope.seq > sent_seq);
	CHECK_EQ(sent[0].envelope.trace.back().error->kind, "interrupted");
	//同じ要求を実行し直さない
	CHECK(host.accept(kPeer, operation(true), context(), portus::chain_request_digest(0x7001, 1, Json::object()), to(2, 2), 2200, out).kind == ChainAdmission::Kind::existing);
	(void)take(out);
	host.poll(2000 + 3600000, out);
	host.poll(2000 + 86400000, out);
	CHECK(out.forget.size() == 1 && out.forget[0] == kKey);
}

TEST(chain_host_json, "chain_host: 画面へは同じ封筒を JSON で返す") {
	ChainHost host;
	ChainHostOutput out;
	ChainDestination screen = to(1, 1);
	screen.encoding = portus::ChainEncoding::json;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, screen, 0, out)));
	complete(host, begin(host), 1, out);
	CHECK_EQ(out.frames.size(), 1u);
	const auto parsed = portus::parse_chain_envelope(Json::parse(out.frames[0].body));
	CHECK(parsed.value && parsed.value->state == ChainState::succeeded);
}

TEST(chain_digest, "chain_host: 要求の比較は ctx と待ち方の項目を除き、キーの順によらない") {
	const Json a = Json::parse(R"({"ctx":{"chain":"a"},"x":1,"y":{"p":1,"q":2},"waitMs":5})");
	const Json b = Json::parse(R"({"y":{"q":2,"p":1},"x":1,"ctx":{"chain":"b"},"waitMs":9})");
	CHECK_EQ(portus::chain_request_digest(1, 1, a, { "waitMs" }), portus::chain_request_digest(1, 1, b, { "waitMs" }));
	CHECK(portus::chain_request_digest(1, 1, a) != portus::chain_request_digest(1, 1, b));
	CHECK(portus::chain_request_digest(1, 1, a) != portus::chain_request_digest(1, 2, a));
	CHECK_EQ(portus::chain_request_digest(1, 1, Json::object({ { "x", 1.5 } })), "");
}

TEST(chain_host_save_while_moving, "chain_host: 保存の間に木が進んでも、保存した所までを規定時間で答える") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(true), context(), kDigest, to(1, 12), 0, out)));
	(void)begin(host);
	host.flush(kKey, 0, out);
	auto* tree = host.tree(kKey);
	const auto first = host.record(kKey)->envelope.seq;
	const auto second = tree->add("1", running("second"), 10).unit;
	out = {};
	host.flush(kKey, 10, out);
	CHECK(out.save.empty());	//1 つ目を書いている間は頼まない
	host.saved(kKey, first, 20, out);
	CHECK_EQ(out.save.size(), 1u);	//残りを頼む
	out = {};
	host.poll(1000, out);
	auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.seq == first && sent[0].envelope.trace.size() == 2);
	const auto next = host.record(kKey)->envelope.seq;
	CHECK_EQ(tree->finish(second, 1100), ChainChange::ok);
	host.saved(kKey, first, 1100, out);	//古い番号は数えない
	CHECK(out.frames.empty());
	host.saved(kKey, next, 1100, out);
	host.poll(1300, out);
	sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.seq == next && sent[0].envelope.trace[0].status == portus::UnitStatus::running);
}

TEST(chain_host_released, "chain_host: 応答か push を待たなくなった番号を、送った後に知らせる") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	host.poll(1000, out);
	CHECK(out.released.empty());	//pending で答えた番号は、続きを待つ
	(void)take(out);
	CHECK(!host.read(kPeer, { "c-81", "1", 0 }, to(1, 13), 1100, out).has_value());
	CHECK(out.released == std::vector<ChainDestination>{ to(1, 12) });	//届け先が移った
	(void)take(out);
	complete(host, unit, 1200, out);
	CHECK(out.released == std::vector<ChainDestination>{ to(1, 13) });
}

TEST(chain_host_bounds, "chain_host: 答えを待つ要求・記録・大きさを、呼び出し元ごとに抑える") {
	ChainHostOptions options;
	options.max_records_per_service = 2;
	ChainHost host(options);
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 1), 0, out)));
	host.set_writable(1, false, 0, out);
	for (std::uint32_t id = 2; id <= 4; ++id) CHECK(!host.read(kPeer, { "c-81", "1", 0 }, to(1, id), 1, out).has_value());
	CHECK(host.read(kPeer, { "c-81", "1", 0 }, to(1, 5), 1, out) == ChainError::busy);
	CHECK(refused_with(host.accept(kPeer, operation(), context(), kDigest, to(1, 5), 1, out), ChainError::busy));
	complete(host, begin(host), 2, out);
	CHECK(started(host.accept(kPeer, operation(), context("c-82"), kDigest, to(2, 1), 3, out)));
	CHECK(refused_with(host.accept(kPeer, operation(), context("c-83"), kDigest, to(2, 2), 3, out), ChainError::busy));
	CHECK(started(host.accept(ChainPeer{ "lictor", "" }, operation(), context(), kDigest, to(3, 1), 3, out)));	//ほかの呼び出し元には影響しない
	CHECK(host.retained_bytes() > 0);	//値の無い単位も数える
	host.poll(86400000 + 100000, out);
	CHECK(started(host.accept(kPeer, operation(), context("c-83"), kDigest, to(2, 2), 86500000, out)));
}

TEST(chain_host_revoke_timer, "chain_host: まとめて送る変化を待っている間に失効しても、時刻が過去に残らない") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kUser, operation(), context(), kDigest, to(1, 12), 0, out)));
	(void)begin(host);
	host.poll(1000, out);
	(void)host.tree(kKey)->add("1", running("more"), 1010);
	host.flush(kKey, 1010, out);
	CHECK_EQ(host.next_due().value(), 1210);
	host.revoke_subject("user-1", 1100, out);
	host.poll(1300, out);
	CHECK(host.next_due().value() > 1300);
}

TEST(chain_host_revoked_again, "chain_host: 認証し直した後にまた失効したら、また止める") {
	bool valid = true;
	ChainHostOptions options;
	options.subject_valid = [&](const std::string&) { return valid; };
	ChainHost host(options);
	ChainHostOutput out;
	CHECK(started(host.accept(kUser, operation(), context(), kDigest, to(1, 12), 0, out)));
	const auto unit = begin(host);
	host.revoke_all_subjects(10, out);
	CHECK(!host.read(kUser, { "c-81", "1", 0 }, to(2, 1), 20, out).has_value());
	auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].envelope.trace.size() == 2);
	valid = false;
	CHECK_EQ(host.tree(kKey)->set_result(unit, Json::object({ { "secret", 1 } })), ChainChange::ok);
	host.flush(kKey, 30, out);
	CHECK(out.frames.empty());
}

TEST(chain_host_bad_input, "chain_host: 後で読めなくなる宣言・識別・digest を受け付けない") {
	ChainHost host;
	ChainHostOutput out;
	ChainOperation unnamed = operation();
	unnamed.root_name = "Root Name";
	CHECK(refused_with(host.accept(kPeer, unnamed, context(), kDigest, to(1, 1), 0, out), ChainError::unavailable));
	ChainOperation endless = operation();
	endless.timeout_ms = 0;
	CHECK(refused_with(host.accept(kPeer, endless, context(), kDigest, to(1, 1), 0, out), ChainError::unavailable));
	CHECK(refused_with(host.accept(ChainPeer{ "bad name", "" }, operation(), context(), kDigest, to(1, 1), 0, out), ChainError::invalid_argument));
	CHECK(refused_with(host.accept(ChainPeer{ "concordia", std::string(257, 'u') }, operation(), context(), kDigest, to(1, 1), 0, out), ChainError::invalid_argument));
	CHECK(refused_with(host.accept(kPeer, operation(), context(), "", to(1, 1), 0, out), ChainError::invalid_argument));
	CHECK_EQ(host.active(), 0u);

	//受け取れる深さの params なら、必ず比べられる
	std::string deep = R"({"a":)";
	for (int i = 0; i < 15; ++i) deep += "[";
	deep += "1";
	for (int i = 0; i < 15; ++i) deep += "]";
	const Json params = Json::parse(deep + "}");
	CHECK(portus::cbor_encode(params).bytes.has_value());
	CHECK_EQ(portus::chain_request_digest(1, 1, params).size(), 64u);
}

TEST(chain_host_many_items, "chain_host: 数の多い結果も、受け手の既定の上限で読める大きさに分ける") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(started(host.accept(kPeer, operation(), context(), kDigest, to(1, 12), 0, out)));
	auto* tree = host.tree(kKey);
	CHECK_EQ(tree->start("1", 0), ChainChange::ok);
	for (int i = 0; i < 8; ++i) {
		const auto unit = tree->add("1", running("numbers"), 0).unit;
		Json::Array numbers(16000, Json(1));
		CHECK_EQ(tree->set_result(unit, Json::object({ { "n", Json(std::move(numbers)) } })), ChainChange::ok);
		CHECK_EQ(tree->finish(unit, 1), ChainChange::ok);
	}
	CHECK_EQ(tree->set_data(Json::object(), 1), ChainChange::ok);
	CHECK_EQ(tree->finish("1", 1), ChainChange::ok);
	host.flush(kKey, 1, out);
	CHECK(out.frames.size() >= 2);
	CHECK_EQ(take(out).back().envelope.state, ChainState::succeeded);	//take が既定の上限で読む
}

TEST(chain_host_answer_only, "chain_host: HTTPS の要求には答えるだけで、WebSocket の届け先を動かさない") {
	ChainHost host;
	ChainHostOutput out;
	ChainDestination https = to(1, 0);
	https.encoding = portus::ChainEncoding::json;
	https.answer_only = true;
	CHECK(started(host.accept(kUser, operation(), context(), kDigest, https, 0, out)));
	const auto unit = begin(host);
	host.poll(1000, out);
	CHECK(out.frames.size() == 1 && out.released == std::vector<ChainDestination>{ https });
	out = {};
	CHECK(!host.read(kUser, { "c-81", "1", 0 }, to(2, 7), 1100, out).has_value());	//WebSocket
	(void)take(out);
	https.request_id = 1;
	CHECK(!host.read(kUser, { "c-81", "1", 0 }, https, 1200, out).has_value());	//続きを確かめる GET
	CHECK_EQ(out.frames.size(), 1u);
	out = {};
	complete(host, unit, 1300, out);
	const auto sent = take(out);
	CHECK(sent.size() == 1 && sent[0].connection == 2 && sent[0].kind == ServiceFrameKind::push);
}

TEST(chain_host_work_for, "chain_host: 利用者の仕事が残っているかは、終わっていないか、まだ届けていないチェーンで決まる") {
	ChainHost host;
	ChainHostOutput out;
	CHECK(!host.has_work_for("user-1"));
	CHECK(started(host.accept(kUser, operation(), context(), kDigest, to(1, 12), 0, out)));
	CHECK(host.has_work_for("user-1"));
	CHECK(!host.has_work_for("user-2"));
	host.set_writable(1, false, 0, out);
	complete(host, begin(host), 1, out);
	CHECK(host.has_work_for("user-1"));	//終わったが、送れないので答えがまだ届いていない
	host.set_writable(1, true, 2, out);
	CHECK(!host.has_work_for("user-1"));
}
