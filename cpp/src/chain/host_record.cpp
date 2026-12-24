// Domain: service-chain
//同じ要求の識別と、durable なチェーンの保存と復元
#include <algorithm>

#include "message_fields.hpp"
#include "portus/cbor.hpp"
#include "portus/chain_host.hpp"
#include "portus/crypto.hpp"

namespace portus {

using namespace chain_detail;

namespace {

constexpr std::size_t kDigestBytes = 64;
constexpr std::size_t kMaxSubjectBytes = 256;
constexpr std::string_view kContextKey = "ctx";

bool is_digest(std::string_view text) {
	return text.size() == kDigestBytes && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool is_subject(std::string_view text) {
	return !text.empty() && text.size() <= kMaxSubjectBytes;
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
	const auto bytes = cbor_encode(Json::array({ operation, contract_version, Json::from_members(std::move(compared)) })).bytes;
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

std::optional<ChainRecord> ChainHost::record(const ChainKey& key) const {
	const auto found = entries_.find(key);
	if (found == entries_.end()) return std::nullopt;
	const Entry& entry = found->second;
	return ChainRecord{ key, entry.subject, entry.digest, entry.deadline_ms, entry.finished_at_ms, entry.cancel_id,
		entry.operation.operation, entry.operation.contract_version, entry.tree.envelope() };
}

void ChainHost::saved(const ChainKey& key, std::uint64_t seq, std::int64_t now_ms, ChainHostOutput& out) {
	const auto found = entries_.find(key);
	if (found == entries_.end()) return;
	found->second.saved_seq = (std::max)(found->second.saved_seq, seq);
	advance(found, now_ms, out);
}

bool ChainHost::restore(const ChainRecord& record, const ChainOperation& operation, std::int64_t now_ms, ChainHostOutput& out) {
	if (record.operation != operation.operation || record.contract_version != operation.contract_version) return false;
	if (entries_.contains(record.key) || gone_.contains(record.key)) return false;
	auto tree = ChainTree::restore(record.envelope, tree_options(operation, kChainMaxUnits), now_ms);
	if (!tree) return false;
	Entry entry(record.subject, operation, record.digest, std::move(*tree));
	entry.deadline_ms = record.deadline_ms;
	entry.finished_at_ms = record.finished_at_ms.value_or(now_ms);
	entry.cancel_id = record.cancel_id;
	entry.saved_seq = record.envelope.seq;
	entry.counted_bytes = entry.tree.value_bytes();
	total_bytes_ += entry.counted_bytes;
	const auto at = entries_.emplace(record.key, std::move(entry)).first;
	if (*at->second.finished_at_ms + operation.retain_ms <= now_ms) retire(at, now_ms, out);
	else advance(at, now_ms, out);
	return true;
}

}
