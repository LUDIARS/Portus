// Domain: service-chain
//受付・識別・ReadChain・CancelChain・期限と保持
#include "portus/chain_host.hpp"

#include <algorithm>

#include "host_checks.hpp"
#include "value_size.hpp"

namespace portus {

namespace {

constexpr std::int64_t kReturnMarginMs = 1000;	//子の期限を、結果が戻る分だけ早くする
constexpr std::int64_t kMaxPushDelayMs = 1000;
constexpr std::size_t kMaxWaiting = 4;			//1 つのチェーンの、まだ答えていない要求。元の要求と、つなぎ直した ReadChain の分
constexpr std::size_t kUnitBytes = 768;			//単位 1 つの、値を除いた大きさの目安

ChainKey key_of(const ChainPeer& peer, const std::string& chain, const std::string& call) {
	return ChainKey{ peer.service, chain, call };
}

ChainAdmission refuse(ChainError error) {
	return { ChainAdmission::Kind::refused, error };
}

}

ChainHost::ChainHost(ChainHostOptions options) : options_(std::move(options)) {
	options_.push_delay_ms = std::clamp<std::int64_t>(options_.push_delay_ms, 0, kMaxPushDelayMs);
}

ChainTreeOptions ChainHost::tree_options(const ChainOperation& operation, std::size_t unit_limit) const {
	ChainTreeOptions out;
	out.unit_limit = unit_limit;
	out.max_value_bytes = options_.max_body_bytes / chain_detail::kValuesPerBody;
	out.max_total_bytes = options_.max_chain_bytes;
	out.read_only = operation.read_only;
	return out;
}

std::optional<ChainError> ChainHost::refusal(const ChainKey& key, const ChainOperation& operation, const ChainContext& context, std::int64_t now_ms) const {
	if (context.deadline_ms && *context.deadline_ms <= now_ms) return ChainError::invalid_argument;
	const std::size_t depth = chain_unit_depth(context.call) + operation.required_depth - 1;
	if (depth > kChainMaxDepth || operation.required_units > context.unit_limit) return ChainError::limit_exceeded;
	const auto mine = usage_.find(key.service);
	const bool service_full = mine != usage_.end()
		&& (mine->second.active >= options_.max_active_per_service || mine->second.records >= options_.max_records_per_service || mine->second.bytes >= options_.max_bytes_per_service);
	const bool full = active_ >= options_.max_active || entries_.size() + gone_.size() >= options_.max_records || total_bytes_ >= options_.max_total_bytes;
	if (service_full || full) return ChainError::busy;
	return std::nullopt;
}

ChainAdmission ChainHost::accept(const ChainPeer& peer, const ChainOperation& operation, const ChainContext& context, std::string digest,
	const ChainDestination& from, std::int64_t now_ms, ChainHostOutput& out) {
	if (!chain_detail::is_declared(operation)) return refuse(ChainError::unavailable);
	if (!chain_detail::is_peer(peer) || !chain_detail::is_digest(digest)) return refuse(ChainError::invalid_argument);
	const ChainKey key = key_of(peer, context.chain, context.call);
	if (gone_.contains(key)) return refuse(ChainError::gone);
	if (const auto found = entries_.find(key); found != entries_.end()) {
		const Entry& entry = found->second;
		if (entry.subject != peer.subject || entry.digest != digest) return refuse(ChainError::conflict);
		if (!wait_for_answer(found, from, now_ms, 0, out)) return refuse(ChainError::busy);
		advance(found, now_ms, out);
		return { ChainAdmission::Kind::existing, {} };
	}
	if (const auto error = refusal(key, operation, context, now_ms)) return refuse(*error);

	Entry entry(peer.subject, operation, std::move(digest), ChainTree(context.chain, context.call, operation.root_name, tree_options(operation, context.unit_limit)));
	entry.deadline_ms = (std::min)(now_ms + operation.timeout_ms, context.deadline_ms.value_or(now_ms + operation.timeout_ms));
	const auto at = entries_.emplace(key, std::move(entry)).first;
	++active_;
	Usage& usage = usage_[key.service];
	++usage.active;
	++usage.records;
	const std::int64_t wait_ms = (std::min)({ operation.wait_ms, kChainMaxWaitMs, context.wait_ms.value_or(kChainMaxWaitMs) });
	(void)wait_for_answer(at, from, now_ms + wait_ms, 0, out);	//最初の 1 つなので、必ず入る
	advance(at, now_ms, out);
	return { ChainAdmission::Kind::started, {} };
}

//始めたサービスと利用者のものだけを見つける。違えば、有無を示さない
std::optional<ChainError> ChainHost::find_for(const ChainPeer& peer, const ChainKey& key, Entries::iterator& found) {
	if (const auto gone = gone_.find(key); gone != gone_.end()) return visible_to(gone->second.subject, peer) ? ChainError::gone : ChainError::not_found;
	found = entries_.find(key);
	if (found == entries_.end() || !visible_to(found->second.subject, peer)) return ChainError::not_found;
	return std::nullopt;
}

std::optional<ChainError> ChainHost::read(const ChainPeer& peer, const ReadChainRequest& request, const ChainDestination& from, std::int64_t now_ms, ChainHostOutput& out) {
	auto found = entries_.end();
	if (const auto error = find_for(peer, key_of(peer, request.chain, request.call), found)) return error;
	if (!wait_for_answer(found, from, now_ms, request.after_seq, out)) return ChainError::busy;
	advance(found, now_ms, out);
	return std::nullopt;
}

ChainHost::CancelResult ChainHost::cancel(const ChainPeer& peer, const CancelChainRequest& request, std::int64_t now_ms, ChainHostOutput& out) {
	auto found = entries_.end();
	if (const auto error = find_for(peer, key_of(peer, request.chain, request.call), found)) return { error, {} };
	Entry& entry = found->second;
	CancelChainReply reply;
	if (entry.tree.finished()) {
		reply.disposition = CancelDisposition::already_terminal;
	} else if (!entry.operation.cancellable) {
		return { ChainError::cancel_unsupported, {} };
	} else if (entry.tree.cancel_requested()) {
		reply.disposition = CancelDisposition::already_requested;
	} else {
		entry.cancel_id = request.cancel_id;
		entry.tree.cancel(now_ms);
		advance(found, now_ms, out);
		if (entry.operation.durable && !unsaved(entry)) out.save.push_back(found->first);
	}
	reply.state = entry.tree.state();
	reply.seq = entry.tree.seq();
	return { std::nullopt, reply };
}

bool ChainHost::wait_for_answer(Entries::iterator at, const ChainDestination& from, std::int64_t due_ms, std::uint64_t after_seq, ChainHostOutput& out) {
	Entry& entry = at->second;
	if (entry.waiting.size() >= kMaxWaiting) return false;
	entry.waiting.push_back(Waiting{ from, due_ms, after_seq, entry.subject_lost });
	if (!from.answer_only) {
		clear_target(entry, out);
		entry.target = Target{ from, false, 0, entry.subject_lost };
	}
	entry.connections.insert(from.connection);
	by_connection_[from.connection].insert(at->first);
	return true;
}

ChainTree* ChainHost::tree(const ChainKey& key) {
	const auto found = entries_.find(key);
	return found == entries_.end() ? nullptr : &found->second.tree;
}

void ChainHost::flush(const ChainKey& key, std::int64_t now_ms, ChainHostOutput& out) {
	const auto found = entries_.find(key);
	if (found != entries_.end()) advance(found, now_ms, out);
}

std::optional<ChainContext> ChainHost::child_context(const ChainKey& key, const std::string& unit, std::int64_t now_ms) const {
	const auto found = entries_.find(key);
	if (found == entries_.end()) return std::nullopt;
	const Entry& entry = found->second;
	const auto unit_limit = entry.tree.call_limit(unit);
	if (!unit_limit) return std::nullopt;
	ChainContext out;
	out.chain = key.chain;
	out.call = unit;
	out.unit_limit = *unit_limit;
	out.deadline_ms = (std::max)(now_ms + 1, entry.deadline_ms - kReturnMarginMs);
	for (const Waiting& waiting : entry.waiting) {
		const std::int64_t left = (std::max)(std::int64_t{ 1 }, waiting.due_ms - now_ms);
		out.wait_ms = (std::min)(left, out.wait_ms.value_or(left));
	}
	return out;
}

void ChainHost::set_timer(Entries::iterator at) {
	Entry& entry = at->second;
	std::int64_t due = entry.finished_at_ms ? *entry.finished_at_ms + entry.operation.retain_ms : entry.deadline_ms;
	if (shown_seq(entry) > 0) {
		for (const Waiting& waiting : entry.waiting) {
			if (!blocked(waiting.to)) due = (std::min)(due, waiting.due_ms);
		}
		if (entry.push_due_ms) due = (std::min)(due, *entry.push_due_ms);
	}
	if (entry.timer_ms == due) return;
	if (entry.timer_ms) timers_.erase({ *entry.timer_ms, at->first });
	entry.timer_ms = due;
	timers_.emplace(due, at->first);
}

std::optional<std::int64_t> ChainHost::next_due() const {
	std::optional<std::int64_t> due;
	if (!timers_.empty()) due = timers_.begin()->first;
	if (!gone_order_.empty()) due = (std::min)(gone_order_.begin()->first, due.value_or(gone_order_.begin()->first));
	return due;
}

void ChainHost::poll(std::int64_t now_ms, ChainHostOutput& out) {
	//進めた項目の時刻がまた now 以前になっても、1 回の poll では 1 度だけ進める
	std::vector<ChainKey> due;
	for (auto it = timers_.begin(); it != timers_.end() && it->first <= now_ms; ++it) due.push_back(it->second);
	for (const ChainKey& key : due) {
		const auto at = entries_.find(key);
		if (at == entries_.end()) continue;
		Entry& entry = at->second;
		if (entry.finished_at_ms && *entry.finished_at_ms + entry.operation.retain_ms <= now_ms) {
			retire(at, now_ms, out);
			continue;
		}
		if (!entry.tree.finished() && entry.deadline_ms <= now_ms) {
			entry.tree.expire(now_ms);
		}
		advance(at, now_ms, out);
	}
	while (!gone_order_.empty() && gone_order_.begin()->first <= now_ms) {
		const ChainKey key = gone_order_.begin()->second;
		if (gone_.at(key).durable) out.forget.push_back(key);
		drop_record(key.service);
		gone_.erase(key);
		gone_order_.erase(gone_order_.begin());
	}
}

//封筒を捨て、識別の記録だけを残す
void ChainHost::retire(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out) {
	Entry& entry = at->second;
	const ChainKey key = at->first;
	for (const std::uint64_t connection : entry.connections) {
		const auto found = by_connection_.find(connection);
		if (found == by_connection_.end()) continue;
		found->second.erase(key);
		if (found->second.empty()) by_connection_.erase(found);
	}
	if (entry.timer_ms) timers_.erase({ *entry.timer_ms, key });
	total_bytes_ -= entry.counted_bytes;
	usage_.at(key.service).bytes -= entry.counted_bytes;
	const std::int64_t until = *entry.finished_at_ms + kChainIdentityMs;
	const bool durable = entry.operation.durable;
	if (until > now_ms) {
		gone_.emplace(key, Gone{ entry.subject, until, durable });
		gone_order_.emplace(until, key);
	} else {
		if (durable) out.forget.push_back(key);
		drop_record(key.service);
	}
	entries_.erase(at);
}

void ChainHost::drop_record(const std::string& service) {
	const auto usage = usage_.find(service);
	if (--usage->second.records == 0) usage_.erase(usage);
}

void ChainHost::count_bytes(Entries::iterator at) {
	Entry& entry = at->second;
	const std::size_t now = entry.tree.value_bytes() + entry.tree.unit_count() * kUnitBytes;
	Usage& usage = usage_.at(at->first.service);
	total_bytes_ = total_bytes_ - entry.counted_bytes + now;
	usage.bytes = usage.bytes - entry.counted_bytes + now;
	entry.counted_bytes = now;
}

//答えも push も待っていない接続との結び付きを外す。長く続く接続に、終わったチェーンを溜めない
void ChainHost::unlink_idle(Entries::iterator at) {
	Entry& entry = at->second;
	std::erase_if(entry.connections, [&](std::uint64_t connection) {
		const bool waits = std::any_of(entry.waiting.begin(), entry.waiting.end(), [&](const Waiting& waiting) { return waiting.to.connection == connection; });
		if (waits || (entry.target && entry.target->to.connection == connection)) return false;
		const auto found = by_connection_.find(connection);
		if (found != by_connection_.end() && found->second.erase(at->first) > 0 && found->second.empty()) by_connection_.erase(found);
		return true;
	});
}

void ChainHost::set_writable(std::uint64_t connection, bool writable, std::int64_t now_ms, ChainHostOutput& out) {
	const bool changed = writable ? blocked_.erase(connection) > 0 : blocked_.insert(connection).second;
	const auto found = by_connection_.find(connection);
	if (!changed || found == by_connection_.end()) return;
	const std::set<ChainKey> keys = found->second;
	for (const ChainKey& key : keys) flush(key, now_ms, out);
}

void ChainHost::drop_connection(std::uint64_t connection) {
	blocked_.erase(connection);
	const auto found = by_connection_.find(connection);
	if (found == by_connection_.end()) return;
	const std::set<ChainKey> keys = std::move(found->second);
	by_connection_.erase(found);
	for (const ChainKey& key : keys) {
		const auto at = entries_.find(key);
		if (at == entries_.end()) continue;
		Entry& entry = at->second;
		entry.connections.erase(connection);
		std::erase_if(entry.waiting, [&](const Waiting& waiting) { return waiting.to.connection == connection; });
		if (entry.target && entry.target->to.connection == connection) {
			entry.target.reset();
			entry.push_due_ms.reset();
		}
		set_timer(at);
	}
}

void ChainHost::lose_subject(Entries::iterator at, std::int64_t now_ms) {
	Entry& entry = at->second;
	entry.subject_lost = true;
	for (Waiting& waiting : entry.waiting) waiting.after_revoke = false;
	if (entry.target) entry.target->after_revoke = false;
	if (entry.tree.finished() || entry.tree.revoked()) return;
	entry.tree.revoke(now_ms);
}

void ChainHost::revoke_subject(const std::string& subject, std::int64_t now_ms, ChainHostOutput& out) {
	if (subject.empty()) return;
	for (auto at = entries_.begin(); at != entries_.end(); ++at) {
		if (at->second.subject != subject) continue;
		lose_subject(at, now_ms);
		advance(at, now_ms, out);
	}
}

bool ChainHost::has_work_for(const std::string& subject) const {
	return std::any_of(entries_.begin(), entries_.end(), [&](const auto& item) {
		const Entry& entry = item.second;
		return entry.subject == subject && (!entry.tree.finished() || entry.target || !entry.waiting.empty());
	});
}

void ChainHost::revoke_all_subjects(std::int64_t now_ms, ChainHostOutput& out) {
	for (auto at = entries_.begin(); at != entries_.end(); ++at) {
		if (at->second.subject.empty()) continue;
		lose_subject(at, now_ms);
		advance(at, now_ms, out);
	}
}

}
