// Domain: service-chain
#include "portus/chain_call.hpp"

#include <algorithm>
#include <utility>

#include "portus/cbor.hpp"

namespace portus {

namespace {

constexpr const char* kSubjectRevoked = "subject-revoked";

std::size_t size_of(const std::optional<Json>& value) {
	if (!value) return 0;
	CborLimits limits;
	const auto encoded = cbor_encode(*value, limits);
	return encoded.bytes ? encoded.bytes->size() : limits.max_bytes;
}

std::size_t size_of(const ChainUnit& unit) {
	return size_of(unit.result) + (unit.req ? size_of(std::optional<Json>(unit.req->input)) : 0);
}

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

//slot の大きさを入れ替える。合計が上限を超えるなら偽
bool ChainCall::charge(const std::string& slot, std::size_t bytes) {
	std::size_t& known = sizes_[slot];
	total_bytes_ = total_bytes_ - known + bytes;
	known = bytes;
	return total_bytes_ <= timing_.max_bytes;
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
	for (const ChainUnit* row : newer) {
		units_.insert_or_assign(row->unit, *row);
		if (units_.size() > context_.unit_limit || !charge(row->unit, size_of(*row))) return Applied::broken;
	}
	if (!is_revoked_notice(envelope)) read_seq_ = (std::max)(read_seq_, envelope.seq);
	if (envelope.data && (!finished() || !data_)) {
		data_ = envelope.data;
		if (!charge(std::string(), size_of(data_))) return Applied::broken;
	}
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

//使っていない番号を、前の続きから探す。無ければ 0
std::uint16_t ChainInbox::take_id() {
	if (slots_.size() >= 65535) return 0;
	const auto after = [](std::uint16_t id) { return id == 65535 ? std::uint16_t{ 1 } : static_cast<std::uint16_t>(id + 1); };
	std::uint16_t id = next_id_;
	while (slots_.contains(id)) id = after(id);
	next_id_ = after(id);
	return id;
}

std::uint16_t ChainInbox::open_slot(const std::shared_ptr<ChainCall>& call, bool read) {
	const std::uint16_t id = take_id();
	if (id != 0) slots_.emplace(id, Slot{ call, read, false, next_order_++, false, false });
	return id;
}

std::uint16_t ChainInbox::open_plain() {
	return open_slot(nullptr, false);
}

void ChainInbox::close_plain(std::uint16_t request_id) {
	slots_.erase(request_id);
}

void ChainInbox::give_up(std::uint16_t request_id) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end()) return;
	found->second.call.reset();
	found->second.given_up = true;
}

ChainInbox::Waits ChainInbox::waits_for(std::uint16_t request_id) const {
	const auto found = slots_.find(request_id);
	if (found == slots_.end()) return Waits::nothing;
	if (found->second.given_up) return Waits::given_up;
	return found->second.call ? Waits::chain : Waits::plain;
}

//後の要求が答えられたら、前の要求の番号は、自分の答えを受け切っていて、再構築の途中でもなければ使い終わる
void ChainInbox::release_older(const std::shared_ptr<ChainCall>& call, std::uint64_t order) {
	std::erase_if(slots_, [&](auto& item) {
		Slot& slot = item.second;
		if (slot.call != call || slot.order >= order) return false;
		slot.moved = true;
		return slot.answered && !assembling(item.first);
	});
}

ChainInbox::Received ChainInbox::on_response(std::uint16_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end() || found->second.answered || !found->second.call) return { Verdict::broken, nullptr, false };
	const auto call = found->second.call;
	const bool read = found->second.read;
	const auto applied = call->apply(envelope, now_ms);
	if (applied == ChainCall::Applied::other_chain || applied == ChainCall::Applied::broken) return { Verdict::broken, call, read };
	found->second.answered = true;
	const std::uint64_t order = found->second.order;
	if (envelope.state != ChainState::pending || found->second.moved) slots_.erase(found);
	release_older(call, order);
	return { applied == ChainCall::Applied::advanced ? Verdict::advanced : Verdict::ignored, call, read };
}

ChainInbox::Received ChainInbox::on_push(std::uint16_t request_id, const ChainEnvelope& envelope, std::int64_t now_ms) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end() || !found->second.call) return { Verdict::broken, nullptr, false };
	if (!found->second.answered) return { Verdict::ignored, nullptr, false };
	const auto call = found->second.call;
	const bool read = found->second.read;
	const auto applied = call->apply(envelope, now_ms);
	if (applied == ChainCall::Applied::other_chain) return { Verdict::ignored, call, read };
	if (applied == ChainCall::Applied::broken) return { Verdict::broken, call, read };
	if (envelope.state != ChainState::pending || found->second.moved) slots_.erase(found);
	return { applied == ChainCall::Applied::advanced ? Verdict::advanced : Verdict::ignored, call, read };
}

ChainInbox::Received ChainInbox::on_error(std::uint16_t request_id) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end() || found->second.answered || found->second.given_up) return { Verdict::broken, nullptr, false };
	const Received received{ Verdict::advanced, found->second.call, found->second.read };
	slots_.erase(found);
	return received;
}

ChainInbox::Verdict ChainInbox::on_given_up(std::uint16_t request_id, ServiceFrameKind kind, bool end_stream) {
	const auto found = slots_.find(request_id);
	if (found == slots_.end() || !found->second.given_up || service_frame_side(kind) != ServiceFrameSide::caller) return Verdict::broken;
	Slot& slot = found->second;
	if (kind == ServiceFrameKind::push && !slot.answered) return Verdict::ignored;
	if (kind != ServiceFrameKind::push && std::exchange(slot.answered, true)) return Verdict::broken;	//応答は 1 つだけ
	if (end_stream || kind == ServiceFrameKind::error || slot.moved) slots_.erase(found);
	return Verdict::ignored;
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
