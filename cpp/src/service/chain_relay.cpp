// Domain: service-connection
#include "portus/chain_relay.hpp"

#include <memory>
#include <utility>

#include "chain_core.hpp"

namespace portus {

namespace {

//相手の終わり方が封筒で分からなかったときに、単位を終える
void close_unit(ChainTree& tree, const std::string& unit, const ServiceChainEnd& end) {
	const std::int64_t now = chain_now_ms();
	switch (end.kind) {
	case ServiceChainEnd::Kind::finished: return;	//observe が写した
	case ServiceChainEnd::Kind::refused: (void)tree.refuse(unit, end.failure.code, end.failure.retryable, now); return;
	case ServiceChainEnd::Kind::unsent: (void)tree.fail(unit, ChainProblem{ "unreachable", true, std::nullopt }, UnitEffect::none, now); return;
	case ServiceChainEnd::Kind::withdrawn: (void)tree.confirm_cancelled(unit, UnitEffect::none, now); return;
	case ServiceChainEnd::Kind::unknown: (void)tree.fail(unit, ChainProblem{ "interrupted", false, std::nullopt }, UnitEffect::unknown, now); return;
	}
}

}

bool relay_chain(const ChainWork& work, ServiceClient& client, ChainRelayCall call) {
	const auto context = work.child_context(call.unit);
	if (!context || !call.filter) return false;
	ServiceChainCall request;
	request.operation = call.operation;
	request.contract_version = call.contract_version;
	request.params = std::move(call.params);
	request.context = *context;
	request.timing = call.timing;
	request.durable = call.durable;
	request.subject = call.subject;
	struct Shared {
		std::string unit;
		ChainTree::RowFilter filter;
		std::function<void(ChainTree& tree)> after;
	};
	const auto shared = std::make_shared<const Shared>(Shared{ std::move(call.unit), std::move(call.filter), std::move(call.after) });
	client.call_chain(std::move(request), ServiceChainEvents{
		.advanced = [work, shared](const ChainEnvelope& envelope, const ChainCall&) {
			work.update([shared, envelope](ChainTree& tree) {
				(void)tree.observe(shared->unit, envelope, shared->filter, chain_now_ms());
				if (shared->after) shared->after(tree);
			});
		},
		.ended = [work, shared](const ServiceChainEnd& end, const ChainCall&) {
			if (end.kind == ServiceChainEnd::Kind::finished) return;
			work.update([shared, end](ChainTree& tree) {
				close_unit(tree, shared->unit, end);
				if (shared->after) shared->after(tree);
			});
		},
	});
	return true;
}

void cancel_relay(const ChainWork& work, ServiceClient& client, const std::string& unit, const std::string& cancel_id, const std::string& reason) {
	client.cancel_chain(work.key().chain, unit, cancel_id, reason);
}

}
