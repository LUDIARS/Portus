// Domain: service-chain
//残してはいけない値を返す操作 (仕様の durable: status-only)
#include <string>

#include "portus/cbor.hpp"
#include "portus/chain_host.hpp"
#include "test.hpp"

using portus::ChainAdmission;
using portus::ChainChange;
using portus::ChainContext;
using portus::ChainDestination;
using portus::ChainEnvelope;
using portus::ChainError;
using portus::ChainHost;
using portus::ChainHostOutput;
using portus::ChainKey;
using portus::ChainOperation;
using portus::ChainPeer;
using portus::ChainRecord;
using portus::ChainState;
using portus::Json;
using portus::UnitEffect;
using portus::UnitSpec;

namespace {

const ChainPeer kPeer{ "actio", "" };
const ChainKey kKey{ "actio", "c-1", "1" };
const std::string kDigest(64, 'd');
const std::string kValue = "do-not-keep";
constexpr std::int64_t kDayMs = 86400000;

ChainOperation operation() {
	ChainOperation out;
	out.operation = 0x7002;
	out.root_name = "terminal-command";
	out.timeout_ms = 60000;
	out.retain_ms = 60000;
	out.durable = true;
	out.status_only = true;
	return out;
}

ChainContext context() {
	ChainContext out;
	out.chain = "c-1";
	return out;
}

//保存して読み直した record
ChainRecord store(ChainHost& host, std::int64_t now, ChainHostOutput& out) {
	const auto record = host.record(kKey);
	const std::string text = to_json(*record).dump();
	CHECK(text.find(kValue) == std::string::npos);
	const auto parsed = portus::parse_chain_record(Json::parse(text));
	CHECK_EQ(parsed.problem, "");
	host.saved(kKey, record->envelope.seq, now, out);
	return parsed.value.value_or(ChainRecord{});
}

ChainEnvelope envelope_of(const portus::ChainOutgoing& frame) {
	const auto parsed = portus::parse_chain_envelope(*portus::cbor_decode(frame.body).value);
	CHECK_EQ(parsed.problem, "");
	return parsed.value.value_or(ChainEnvelope{});
}

//値のある単位を 1 つ終え、1 つ動かしておく。動いている方の番号を返す
std::string work(ChainHost& host, ChainHostOutput& out) {
	CHECK(host.accept(kPeer, operation(), context(), kDigest, ChainDestination{ 1, 1 }, 0, out).kind == ChainAdmission::Kind::started);
	auto* tree = host.tree(kKey);
	CHECK_EQ(tree->start("1", 0), ChainChange::ok);
	UnitSpec read;
	read.name = "read";
	read.key = kValue;
	read.start = true;
	const auto done = tree->add("1", read, 0);
	CHECK_EQ(done.change, ChainChange::ok);
	CHECK_EQ(tree->set_result(done.unit, Json::object({ { "value", kValue } })), ChainChange::ok);
	CHECK_EQ(tree->finish(done.unit, 10, UnitEffect::none), ChainChange::ok);
	//ほかのサービスに渡した依頼の内容も残さない
	UnitSpec call;
	call.name = "resolve";
	call.required = false;
	call.start = true;
	call.req = portus::UnitRequest{ "excubitor", "secrets.resolve", Json::object({ { "name", kValue } }) };
	call.call_unit_limit = 1;
	const auto refused = tree->add("1", call, 0);
	CHECK_EQ(refused.change, ChainChange::ok);
	CHECK_EQ(tree->refuse(refused.unit, 0x0304, false, 10), ChainChange::ok);
	UnitSpec run;
	run.name = "run";
	run.start = true;
	const auto running = tree->add("1", run, 10);
	CHECK_EQ(running.change, ChainChange::ok);
	host.flush(kKey, 10, out);
	return running.unit;
}

void complete(ChainHost& host, const std::string& unit, ChainHostOutput& out) {
	auto* tree = host.tree(kKey);
	CHECK_EQ(tree->finish(unit, 20, UnitEffect::committed), ChainChange::ok);
	CHECK_EQ(tree->set_data(Json::object({ { "output", kValue } }), 20), ChainChange::ok);
	CHECK_EQ(tree->finish("1", 20), ChainChange::ok);
	host.flush(kKey, 20, out);
}

}

TEST(chain_status_only_live, "chain_status_only: 記録には値を入れず、動いている間は値を答える") {
	ChainHost host;
	ChainHostOutput out;
	complete(host, work(host, out), out);
	CHECK(out.frames.empty());	//保存が済むまで答えないのは durable と同じ
	(void)store(host, 30, out);
	CHECK_EQ(out.frames.size(), 1u);
	const ChainEnvelope answer = envelope_of(out.frames.at(0));
	CHECK(answer.state == ChainState::succeeded && answer.data->dump().find(kValue) != std::string::npos);
}

TEST(chain_status_only_finished, "chain_status_only: 終わった後の再起動では GONE を返し、同じ要求を実行しない") {
	ChainHostOutput out;
	ChainRecord record;
	{
		ChainHost host;
		complete(host, work(host, out), out);
		record = store(host, 30, out);
	}
	out = {};
	ChainHost host;
	CHECK(host.restore(record, operation(), 100, out));
	CHECK_EQ(host.retained_bytes(), 0u);
	const auto again = host.accept(kPeer, operation(), context(), kDigest, ChainDestination{ 2, 1 }, 100, out);
	CHECK(again.kind == ChainAdmission::Kind::refused && again.error == ChainError::gone);
	CHECK(host.read(kPeer, { "c-1", "1", 0 }, ChainDestination{ 2, 2 }, 100, out) == ChainError::gone);
	CHECK(out.save.empty() && out.frames.empty() && out.forget.empty());
	host.poll(20 + kDayMs, out);
	CHECK(out.forget.size() == 1 && out.forget[0] == kKey);
}

TEST(chain_status_only_interrupted, "chain_status_only: 途中の再起動では、保存した後に、根の行だけの interrupted を答える") {
	ChainHostOutput out;
	ChainRecord record;
	{
		ChainHost host;
		(void)work(host, out);
		record = store(host, 30, out);
	}
	out = {};
	ChainHost host;
	CHECK(host.restore(record, operation(), 100, out));
	CHECK(!host.read(kPeer, { "c-1", "1", 0 }, ChainDestination{ 2, 1 }, 110, out).has_value());
	CHECK(out.frames.empty() && !out.save.empty());	//値の抜けた途中の姿を見せない
	const ChainRecord ended = store(host, 120, out);
	CHECK_EQ(out.frames.size(), 1u);
	const ChainEnvelope answer = envelope_of(out.frames.at(0));
	CHECK(answer.state == ChainState::failed && !answer.data);
	CHECK_EQ(answer.trace.size(), 1u);
	CHECK(answer.trace.at(0).error->kind == "interrupted" && answer.trace.at(0).effect == UnitEffect::unknown);
	CHECK(host.accept(kPeer, operation(), context(), kDigest, ChainDestination{ 2, 2 }, 130, out).kind == ChainAdmission::Kind::existing);

	//もう一度再起動したら、終わったものとして扱う
	ChainHost third;
	CHECK(third.restore(ended, operation(), 200, out));
	CHECK(third.read(kPeer, { "c-1", "1", 0 }, ChainDestination{ 3, 1 }, 200, out) == ChainError::gone);
}

TEST(chain_status_only_declared, "chain_status_only: durable でない操作には付けられない") {
	ChainHost host;
	ChainHostOutput out;
	ChainOperation wrong = operation();
	wrong.durable = false;
	const auto refused = host.accept(kPeer, wrong, context(), kDigest, ChainDestination{ 1, 1 }, 0, out);
	CHECK(refused.kind == ChainAdmission::Kind::refused && refused.error == ChainError::unavailable);
}
