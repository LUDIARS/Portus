// Domain: service-chain
//同じ要求の識別と、durable なチェーンの保存と復元
#include <algorithm>

#include "host_checks.hpp"
#include "message_fields.hpp"
#include "portus/cbor.hpp"
#include "portus/chain_host.hpp"
#include "portus/crypto.hpp"

namespace portus {

using namespace chain_detail;

namespace {

constexpr std::string_view kContextKey = "ctx";

//保存してよいのは、単位の番号・名前・関係・状態・時刻・effect・error の種類だけ
void drop_values(ChainEnvelope& envelope) {
	for (ChainUnit& unit : envelope.trace) {
		keep_chain_outline(unit);
		unit.key.clear();
	}
	envelope.data.reset();
	if (envelope.state == ChainState::succeeded) envelope.data = Json::object();	//成功した封筒には要る
}

ChainRecord read_record(const Json& json, Problem& problem) {
	Fields fields(json, "$",
		{ "service", "subject", "digest", "deadlineMs", "finishedAtMs", "cancelId", "operation", "contractVersion", "envelope" }, problem);
	ChainRecord out;
	out.key.service = fields.text("service", chain_id_valid);
	out.subject = fields.optional_text("subject", is_subject);
	out.digest = fields.text("digest", is_digest);
	out.deadline_ms = fields.integer("deadlineMs", 0, kMaxInteger);
	out.finished_at_ms = fields.optional_integer("finishedAtMs", 0, kMaxInteger);
	out.cancel_id = fields.optional_text("cancelId", chain_id_valid);
	out.operation = static_cast<std::uint16_t>(fields.integer("operation", 0, 0xFFFF));
	out.contract_version = static_cast<std::uint16_t>(fields.integer("contractVersion", 0, 0xFFFF));
	auto envelope = parse_chain_envelope(fields.required("envelope"));
	if (!envelope.value) {
		fields.fail("envelope", envelope.problem);
		return out;
	}
	out.envelope = std::move(*envelope.value);
	out.key.chain = out.envelope.chain;
	out.key.call = out.envelope.call;
	return out;
}

}

std::string chain_request_digest(std::uint16_t operation, std::uint16_t contract_version, const Json& params, const std::vector<std::string>& excluded) {
	Json::Object compared;
	for (const auto& member : params.members()) {
		const bool skipped = member.first == kContextKey || std::find(excluded.begin(), excluded.end(), member.first) != excluded.end();
		if (!skipped) compared.push_back(member);
	}
	//受け取れた params なら、包んだ分だけ大きくなっても必ず書ける
	CborLimits limits;
	limits.max_bytes += 16;
	limits.max_items += 8;
	limits.max_depth += 1;
	const auto bytes = cbor_encode(Json::array({ operation, contract_version, Json::from_members(std::move(compared)) }), limits).bytes;
	return bytes ? hex(sha256(*bytes)) : std::string();
}

Json to_json(const ChainRecord& record) {
	Json out = Json::object({ { "service", record.key.service } });
	if (!record.subject.empty()) out.set("subject", record.subject);
	out.set("digest", record.digest);
	out.set("deadlineMs", record.deadline_ms);
	if (record.finished_at_ms) out.set("finishedAtMs", *record.finished_at_ms);
	if (!record.cancel_id.empty()) out.set("cancelId", record.cancel_id);
	out.set("operation", record.operation);
	out.set("contractVersion", record.contract_version);
	out.set("envelope", to_json(record.envelope));
	return out;
}

ChainParsed<ChainRecord> parse_chain_record(const Json& json) noexcept {
	Problem problem;
	ChainRecord record = read_record(json, problem);
	if (!problem.empty()) return { std::nullopt, problem.take() };
	return { std::move(record), {} };
}

std::optional<ChainRecord> ChainHost::record(const ChainKey& key) {
	const auto found = entries_.find(key);
	if (found == entries_.end()) return std::nullopt;
	Entry& entry = found->second;
	entry.saving = Shown{ entry.tree.envelope(), entry.tree.urgent_seq() };
	ChainRecord out{ key, entry.subject, entry.digest, entry.deadline_ms, entry.finished_at_ms, entry.cancel_id,
		entry.operation.operation, entry.operation.contract_version, entry.saving->envelope };
	if (entry.operation.status_only) drop_values(out.envelope);
	return out;
}

void ChainHost::saved(const ChainKey& key, std::uint64_t seq, std::int64_t now_ms, ChainHostOutput& out) {
	const auto found = entries_.find(key);
	if (found == entries_.end()) return;
	Entry& entry = found->second;
	if (!entry.saving || entry.saving->envelope.seq != seq) return;
	entry.saved = std::move(entry.saving);
	entry.saving.reset();
	entry.saved_seq = seq;
	advance(found, now_ms, out);
}

bool ChainHost::can_take_back(const ChainRecord& record, const ChainOperation& operation) const {
	if (record.operation != operation.operation || record.contract_version != operation.contract_version) return false;
	return is_declared(operation) && !entries_.contains(record.key) && !gone_.contains(record.key);
}

//利用者の証明は、前のプロセスのセッションと一緒に失効している。張り直しても、その権限の仕事は再開しない
static bool may_go_on(const ChainRecord& record, const ChainOperation& operation, std::int64_t now_ms) {
	return record.subject.empty() && record.cancel_id.empty() && !operation.status_only && record.deadline_ms > now_ms;
}

//戻した木を台帳に載せる
ChainHost::Entries::iterator ChainHost::take_back(const ChainRecord& record, const ChainOperation& operation, ChainTree tree, bool goes_on) {
	Entry entry(record.subject, operation, record.digest, std::move(tree));
	entry.deadline_ms = record.deadline_ms;
	entry.cancel_id = record.cancel_id;
	entry.saved_seq = record.envelope.seq;
	entry.values_lost = operation.status_only;
	if (!entry.values_lost) entry.saved = Shown{ record.envelope, record.envelope.seq };	//値の無い途中の姿は見せず、次の保存を待つ
	const auto at = entries_.emplace(record.key, std::move(entry)).first;
	auto& usage = usage_[record.key.service];
	++usage.records;
	if (goes_on) {
		++active_;
		++usage.active;
	}
	return at;
}

bool ChainHost::restore(const ChainRecord& record, const ChainOperation& operation, std::int64_t now_ms, ChainHostOutput& out, ChainRestore how) {
	if (!can_take_back(record, operation)) return false;
	if (!may_go_on(record, operation, now_ms)) how = ChainRestore::interrupt;
	auto tree = ChainTree::restore(record.envelope, tree_options(operation, kChainMaxUnits), now_ms, how);
	if (!tree) return false;
	const bool goes_on = !tree->finished();
	const bool was_finished = record.envelope.state != ChainState::pending;
	const auto at = take_back(record, operation, std::move(*tree), goes_on);
	if (!goes_on) at->second.finished_at_ms = record.finished_at_ms.value_or(now_ms);
	count_bytes(at);
	if ((operation.status_only && was_finished) || (!goes_on && *at->second.finished_at_ms + operation.retain_ms <= now_ms)) retire(at, now_ms, out);
	else advance(at, now_ms, out);
	return true;
}

bool ChainHost::rebuild(const ChainRecord& record, const ChainOperation& operation, const std::function<void(ChainTree& tree)>& build,
	std::int64_t now_ms, ChainHostOutput& out) {
	if (!can_take_back(record, operation) || !may_go_on(record, operation, now_ms) || record.envelope.state != ChainState::pending) return false;
	//要求の unitLimit は記録に無い。宣言の数は受け付けたときに、保存した数は足したときに、その内だと確かめてある
	const std::size_t unit_limit = (std::max)(operation.required_units, record.envelope.trace.size());
	ChainTree tree(record.envelope.chain, record.envelope.call, operation.root_name, tree_options(operation, unit_limit));
	build(tree);
	if (!tree.continue_from(record.envelope)) return false;
	advance(take_back(record, operation, std::move(tree), true), now_ms, out);	//終わっていれば、ここで終わりとして数え直す
	return true;
}

}
