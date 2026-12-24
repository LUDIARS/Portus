// Domain: service-chain
#include "portus/chain_message.hpp"

#include "portus/util.hpp"

namespace portus {

namespace {

Json problem_json(const ChainProblem& problem) {
	Json out = Json::object({ { "kind", problem.kind }, { "retryable", problem.retryable } });
	if (problem.retry_after_ms) out.set("retryAfterMs", *problem.retry_after_ms);
	return out;
}

Json response_json(const UnitResponse& response) {
	Json out = Json::object({ { "observed", response.observed } });
	if (response.code) out.set("code", *response.code);
	return out;
}

void set_execution(Json& out, const ChainUnit& unit) {
	if (unit.started_at_ms) out.set("startedAt", iso_time(*unit.started_at_ms));
	if (unit.finished_at_ms) out.set("finishedAt", iso_time(*unit.finished_at_ms));
	if (unit.effect) out.set("effect", to_string(*unit.effect));
	if (unit.result) out.set("result", *unit.result);
	if (unit.error) out.set("error", problem_json(*unit.error));
}

}

Json to_json(const ChainUnit& unit) {
	Json out = Json::object({ { "unit", unit.unit }, { "name", unit.name } });
	if (!unit.key.empty()) out.set("key", unit.key);
	if (!unit.after.empty()) out.set("after", unit.after);
	out.set("status", to_string(unit.status));
	out.set("seq", unit.seq);
	set_execution(out, unit);
	if (unit.req) out.set("req", Json::object({ { "to", unit.req->to }, { "operation", unit.req->operation }, { "input", unit.req->input } }));
	if (unit.res) out.set("res", response_json(*unit.res));
	return out;
}

Json to_json(const ChainEnvelope& envelope) {
	Json out = Json::object({
		{ "chain", envelope.chain },
		{ "call", envelope.call },
		{ "seq", envelope.seq },
		{ "chainState", to_string(envelope.state) },
	});
	if (envelope.data) out.set("data", *envelope.data);
	Json trace = Json::array();
	for (const auto& unit : envelope.trace) trace.push_back(to_json(unit));
	out.set("trace", std::move(trace));
	return out;
}

Json to_json(const ChainContext& context) {
	Json out = Json::object({ { "chain", context.chain }, { "call", context.call }, { "unitLimit", context.unit_limit } });
	if (context.wait_ms) out.set("waitMs", *context.wait_ms);
	if (context.deadline_ms) out.set("deadline", iso_time(*context.deadline_ms));
	return out;
}

Json to_json(const ReadChainRequest& request) {
	return Json::object({ { "chain", request.chain }, { "call", request.call }, { "afterSeq", request.after_seq } });
}

Json to_json(const CancelChainRequest& request) {
	return Json::object({ { "chain", request.chain }, { "call", request.call }, { "cancelId", request.cancel_id }, { "reason", request.reason } });
}

Json to_json(const CancelChainReply& reply) {
	return Json::object({ { "disposition", to_string(reply.disposition) }, { "chainState", to_string(reply.state) }, { "seq", reply.seq } });
}

}
