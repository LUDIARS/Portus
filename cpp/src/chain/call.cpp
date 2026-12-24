// Domain: service-chain
#include "portus/chain_call.hpp"

#include <algorithm>

namespace portus {

namespace {

constexpr const char* kSubjectRevoked = "subject-revoked";

//根の行だけの知らせか。この封筒の seq は、続きを読む番号に使わない
bool is_revoked_notice(const ChainEnvelope& envelope) {
	return envelope.state == ChainState::failed && envelope.trace.size() == 1 && envelope.trace[0].error && envelope.trace[0].error->kind == kSubjectRevoked;
}

}

ChainCall::ChainCall(const ChainContext& context, const ChainCallTiming& timing, std::int64_t now_ms)
	: context_(context)
	, timing_(timing) {
	const std::int64_t deadline = now_ms + timing.timeout_ms;
	finish_ms_ = (std::min)(deadline, context.deadline_ms.value_or(deadline)) + timing.margin_ms;
	check_ms_ = now_ms + (std::min)(timing.wait_ms, context.wait_ms.value_or(timing.wait_ms)) + timing.margin_ms;
}

const ChainUnit* ChainCall::root() const {
	const auto found = units_.find(context_.call);
	return found == units_.end() ? nullptr : &found->second;
}

ChainCall::Applied ChainCall::apply(const ChainEnvelope& envelope, std::int64_t now_ms) {
	if (envelope.chain != context_.chain || envelope.call != context_.call) return Applied::other_chain;
	check_ms_ = (std::max)(finish_ms_, now_ms + timing_.margin_ms);	//答えた後は、終端の期限まで待つ
	const bool ends = envelope.state != ChainState::pending;
	//知らせを受け取った後に、認証し直して読んだ残りの行は受ける
	if (finished() && ends && envelope.state != state_) return Applied::broken;

	std::vector<const ChainUnit*> newer;
	for (const ChainUnit& row : envelope.trace) {
		const auto known = units_.find(row.unit);
		if (known != units_.end() && known->second.seq >= row.seq) continue;
		if (known != units_.end() && is_terminal(known->second.status)) return Applied::broken;
		newer.push_back(&row);
	}
	for (const ChainUnit* row : newer) units_.insert_or_assign(row->unit, *row);
	if (!is_revoked_notice(envelope)) read_seq_ = (std::max)(read_seq_, envelope.seq);
	if (envelope.data && (!finished() || !data_)) data_ = envelope.data;
	const bool finishes = ends && !finished();
	if (ends) state_ = envelope.state;
	return !newer.empty() || finishes ? Applied::advanced : Applied::nothing_new;
}

std::optional<std::int64_t> ChainCall::check_due() const {
	if (finished()) return std::nullopt;
	return check_ms_;
}

void ChainCall::read_sent(std::int64_t now_ms) {
	check_ms_ = now_ms + timing_.margin_ms;
}

std::uint32_t ChainInbox::take_id() {
	while (slots_.contains(next_id_)) ++next_id_;
	return next_id_++;
}

std::uint32_t ChainInbox::open(const std::shared_ptr<ChainCall>& call) {
	const std::uint32_t id = take_id();
	slots_.emplace(id, Slot{ call, false, next_order_++, false });
	return id;
}

std::uint32_t ChainInbox::open_plain() {
	return open(nullptr);
}

void ChainInbox::close_plain(std::uint32_t request_id) {
	slots_.erase(request_id);
}

//後の要求が答えられたら、前の要求の番号は、自分の答えさえ受け取っていれば使い終わる
void ChainInbox::release_older(const std::shared_ptr<ChainCall>& call, std::uint64_t order) {
	std::erase_if(slots_, [&](auto& item) {
		Slot& slot = item.second;
		if (slot.call != call || slot.order >= order) return false;
		slot.moved = true;
		return slot.answered;
	});
}

ChainInbox::Received ChainInbox::on_response(std::uint32_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end() || found->second.answered || !found->second.call) return { Verdict::broken, nullptr };
	const auto call = found->second.call;
	const auto applied = call->apply(envelope, now_ms);
	if (applied == ChainCall::Applied::other_chain || applied == ChainCall::Applied::broken) return { Verdict::broken, call };
	found->second.answered = true;
	const std::uint64_t order = found->second.order;
	if (envelope.state != ChainState::pending || found->second.moved) slots_.erase(found);
	release_older(call, order);
	return { applied == ChainCall::Applied::advanced ? Verdict::advanced : Verdict::ignored, call };
}

ChainInbox::Received ChainInbox::on_push(std::uint32_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end() || !found->second.answered) return { Verdict::ignored, nullptr };
	const auto call = found->second.call;
	const auto applied = call->apply(envelope, now_ms);
	if (applied == ChainCall::Applied::other_chain) return { Verdict::ignored, call };
	if (applied == ChainCall::Applied::broken) return { Verdict::broken, call };
	if (envelope.state != ChainState::pending) slots_.erase(found);
	return { applied == ChainCall::Applied::advanced ? Verdict::advanced : Verdict::ignored, call };
}

ChainInbox::Received ChainInbox::on_error(std::uint32_t request_id) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end() || found->second.answered) return { Verdict::broken, nullptr };
	const auto call = found->second.call;
	slots_.erase(found);
	return { Verdict::advanced, call };
}

std::vector<std::shared_ptr<ChainCall>> ChainInbox::on_disconnect() {
	std::vector<std::shared_ptr<ChainCall>> out;
	for (const auto& [id, slot] : slots_) {
		if (slot.call && !slot.call->finished() && std::find(out.begin(), out.end(), slot.call) == out.end()) out.push_back(slot.call);
	}
	slots_.clear();
	return out;
}

}
