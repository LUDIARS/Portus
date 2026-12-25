// Domain: service-chain
#include "portus/chain_message.hpp"

#include <algorithm>
#include <set>

#include "message_fields.hpp"
#include "message_names.hpp"
#include "portus/util.hpp"

namespace portus {

using namespace chain_detail;

namespace {

constexpr std::size_t kMaxOperationBytes = 128;

bool operation_valid(std::string_view text) {
	return !text.empty() && text.size() <= kMaxOperationBytes && utf8_valid(text);
}

ChainProblem read_problem(const Json& json, std::string path, Problem& problem) {
	Fields fields(json, std::move(path), { "kind", "retryable", "retryAfterMs" }, problem);
	ChainProblem out;
	out.kind = fields.text("kind", chain_name_valid);
	out.retryable = fields.boolean("retryable");
	out.retry_after_ms = fields.optional_integer("retryAfterMs", 1, kChainMaxMs);
	return out;
}

UnitRequest read_request(const Json& json, std::string path, Problem& problem) {
	Fields fields(json, std::move(path), { "to", "operation", "input" }, problem);
	UnitRequest out;
	out.to = fields.text("to", chain_id_valid);
	out.operation = fields.text("operation", operation_valid);
	fields.required("input");
	out.input = fields.optional_map("input").value_or(Json::object());
	return out;
}

UnitResponse read_response(const Json& json, std::string path, Problem& problem) {
	Fields fields(json, std::move(path), { "observed", "code" }, problem);
	UnitResponse out;
	out.observed = fields.boolean("observed");
	if (const auto code = fields.optional_integer("code", 1, 0xFFFF)) out.code = static_cast<std::uint16_t>(*code);
	return out;
}

//status と、付く項目の組み合わせ
void check_outcome(const ChainUnit& unit, Fields& fields) {
	if (unit.error.has_value() != (unit.status == UnitStatus::failed)) fields.fail("error", "does not match the status");
	const bool needs_effect = unit.status == UnitStatus::failed || unit.status == UnitStatus::cancelled || unit.status == UnitStatus::timed_out;
	if (needs_effect && !unit.effect) fields.fail("effect", "missing");
}

void check_after(const ChainUnit& unit, Fields& fields) {
	if (unit.after.empty()) return;
	const bool earlier_sibling = chain_unit_parent(unit.after) == chain_unit_parent(unit.unit) && chain_unit_number(unit.after) < chain_unit_number(unit.unit);
	if (!earlier_sibling || chain_unit_depth(unit.unit) == 1) fields.fail("after", "not an earlier sibling");
}

ChainUnit read_unit(const Json& json, std::string path, Problem& problem) {
	Fields fields(json, std::move(path),
		{ "unit", "name", "key", "after", "status", "seq", "startedAt", "finishedAt", "effect", "result", "error", "req", "res" }, problem);
	ChainUnit out;
	out.unit = fields.text("unit", chain_unit_valid);
	out.name = fields.text("name", chain_name_valid);
	out.key = fields.optional_text("key", chain_id_valid);
	out.after = fields.optional_text("after", chain_unit_valid);
	out.status = fields.named("status", find_status, UnitStatus::accepted);
	out.seq = static_cast<std::uint64_t>(fields.integer("seq", 1, kMaxInteger));
	out.started_at_ms = fields.optional_time("startedAt");
	out.finished_at_ms = fields.optional_time("finishedAt");
	if (fields.find("effect")) out.effect = fields.named("effect", find_effect, UnitEffect::unknown);
	out.result = fields.optional_map("result");
	if (const Json* error = fields.find("error")) out.error = read_problem(*error, fields.path_of("error"), problem);
	if (const Json* req = fields.find("req")) out.req = read_request(*req, fields.path_of("req"), problem);
	if (const Json* res = fields.find("res")) out.res = read_response(*res, fields.path_of("res"), problem);
	if (!problem.empty()) return out;
	check_outcome(out, fields);
	check_after(out, fields);
	return out;
}

void check_root_row(const ChainEnvelope& envelope, const ChainUnit& root, Fields& fields) {
	if (root.status == UnitStatus::skipped || chain_state_of(root.status) != envelope.state) fields.fail("trace", "root status does not match chainState");
	if (root.result) fields.fail("trace", "root row carries a result");
}

//封筒の中での、行どうしの関係
void check_trace(const ChainEnvelope& envelope, Fields& fields) {
	std::uint64_t previous = 0;
	std::set<std::string_view> units;
	for (const ChainUnit& unit : envelope.trace) {
		if (unit.seq <= previous || unit.seq > envelope.seq) fields.fail("trace", "seq out of order");
		previous = unit.seq;
		if (!units.insert(unit.unit).second) fields.fail("trace", "unit listed twice");
		if (envelope.state != ChainState::pending && !is_terminal(unit.status)) fields.fail("trace", "unfinished unit in a finished chain");
		if (unit.unit == envelope.call) check_root_row(envelope, unit, fields);
		else if (!chain_unit_is_under(unit.unit, envelope.call)) fields.fail("trace", "unit outside the call");
	}
}

template <class T, class Read>
ChainParsed<T> parse_with(Read read) {
	Problem problem;
	T value = read(problem);
	if (!problem.empty()) return { std::nullopt, problem.take() };
	return { std::move(value), {} };
}

}

bool chain_problem_valid(const ChainProblem& problem) {
	return chain_name_valid(problem.kind) && (!problem.retry_after_ms || (*problem.retry_after_ms >= 1 && *problem.retry_after_ms <= kChainMaxMs));
}

bool unit_request_valid(const UnitRequest& request) {
	return chain_id_valid(request.to) && operation_valid(request.operation) && request.input.is_object();
}

ChainParsed<ChainEnvelope> parse_chain_envelope(const Json& json) noexcept {
	return parse_with<ChainEnvelope>([&](Problem& problem) {
		Fields fields(json, "$", { "chain", "call", "seq", "chainState", "data", "trace" }, problem);
		ChainEnvelope out;
		out.chain = fields.text("chain", chain_id_valid);
		out.call = fields.text("call", chain_unit_valid);
		out.seq = static_cast<std::uint64_t>(fields.integer("seq", 1, kMaxInteger));
		out.state = fields.named("chainState", find_state, ChainState::pending);
		out.data = fields.optional_map("data");
		if (out.state == ChainState::succeeded && !out.data) fields.fail("data", "missing");
		const Json& trace = fields.required("trace");
		if (!trace.is_array()) fields.fail("trace", "not an array");
		if (trace.items().size() > kChainMaxUnits) fields.fail("trace", "too many units");
		for (const Json& row : trace.items()) {
			if (!problem.empty()) return out;
			out.trace.push_back(read_unit(row, "$.trace[" + std::to_string(out.trace.size()) + "]", problem));
		}
		if (problem.empty()) check_trace(out, fields);
		return out;
	});
}

ChainParsed<ChainContext> parse_chain_context(const Json& json) noexcept {
	return parse_with<ChainContext>([&](Problem& problem) {
		Fields fields(json, "$", { "chain", "call", "unitLimit", "waitMs", "deadline" }, problem);
		ChainContext out;
		out.chain = fields.text("chain", chain_id_valid);
		out.call = fields.text("call", chain_unit_valid);
		out.unit_limit = static_cast<std::size_t>(fields.integer("unitLimit", 1, static_cast<std::int64_t>(kChainMaxUnits)));
		out.wait_ms = fields.optional_integer("waitMs", 1, kChainMaxMs);
		out.deadline_ms = fields.optional_time("deadline");
		return out;
	});
}

ChainParsed<ReadChainRequest> parse_read_chain(const Json& json) noexcept {
	return parse_with<ReadChainRequest>([&](Problem& problem) {
		Fields fields(json, "$", { "chain", "call", "afterSeq" }, problem);
		ReadChainRequest out;
		out.chain = fields.text("chain", chain_id_valid);
		out.call = fields.text("call", chain_unit_valid);
		out.after_seq = static_cast<std::uint64_t>(fields.integer("afterSeq", 0, kMaxInteger));
		return out;
	});
}

ChainParsed<CancelChainRequest> parse_cancel_chain(const Json& json) noexcept {
	return parse_with<CancelChainRequest>([&](Problem& problem) {
		Fields fields(json, "$", { "chain", "call", "cancelId", "reason" }, problem);
		CancelChainRequest out;
		out.chain = fields.text("chain", chain_id_valid);
		out.call = fields.text("call", chain_unit_valid);
		out.cancel_id = fields.text("cancelId", chain_id_valid);
		out.reason = fields.text("reason", chain_name_valid);
		return out;
	});
}

ChainParsed<CancelChainReply> parse_cancel_chain_reply(const Json& json) noexcept {
	return parse_with<CancelChainReply>([&](Problem& problem) {
		Fields fields(json, "$", { "disposition", "chainState", "seq" }, problem);
		CancelChainReply out;
		out.disposition = fields.named("disposition", find_disposition, CancelDisposition::requested);
		out.state = fields.named("chainState", find_state, ChainState::pending);
		out.seq = static_cast<std::uint64_t>(fields.integer("seq", 1, kMaxInteger));
		return out;
	});
}

}
