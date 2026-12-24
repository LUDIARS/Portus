// Domain: service-chain
//答えと push を、いつ、誰に、何を送るか
#include "portus/chain_host.hpp"

namespace portus {

//木が変わったか、時刻が来たときに呼ぶ。送れるものをすべて送る
void ChainHost::advance(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out) {
	Entry& entry = at->second;
	check_subject(at, now_ms, out);
	note_progress(at, now_ms);
	if (unsaved(entry)) {
		out.save.push_back(at->first);
	} else {
		answer_waiting(entry, now_ms, out);
		push_changes(entry, now_ms, out);
	}
	set_timer(at);
}

//送る直前に、利用者の証明が失効していないことを確かめる
void ChainHost::check_subject(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out) {
	const Entry& entry = at->second;
	if (entry.subject.empty() || entry.subject_lost || !options_.subject_valid) return;
	if (!options_.subject_valid(entry.subject)) lose_subject(at, now_ms, out);
}

void ChainHost::note_progress(Entries::iterator at, std::int64_t now_ms) {
	Entry& entry = at->second;
	total_bytes_ += entry.tree.value_bytes();
	total_bytes_ -= entry.counted_bytes;
	entry.counted_bytes = entry.tree.value_bytes();
	if (!entry.tree.finished() || entry.finished_at_ms) return;
	entry.finished_at_ms = now_ms;
	--active_;
	const auto mine = active_by_service_.find(at->first.service);
	if (--mine->second == 0) active_by_service_.erase(mine);
}

//rest が偽なら最初の 1 つだけを送る (残りは、今の届け先が別に受け取る)
void ChainHost::send_pieces(const ChainDestination& to, ServiceFrameKind first, ChainEnvelope envelope, bool rest, ChainHostOutput& out) const {
	const auto pieces = split_chain_envelope(std::move(envelope), to.encoding, options_.max_body_bytes);
	for (std::size_t i = 0; i < pieces.size() && (i == 0 || rest); ++i) {
		const ServiceFrameKind kind = i == 0 ? first : ServiceFrameKind::push;
		out.frames.push_back(ChainOutgoing{ to, kind, encode_chain_envelope(pieces[i], to.encoding), std::nullopt });
	}
}

void ChainHost::answer(Entry& entry, const Waiting& waiting, ChainHostOutput& out) {
	const bool is_target = entry.target && entry.target->to == waiting.to;
	const bool restricted = entry.subject_lost && !waiting.after_revoke;
	const bool withheld = restricted && !entry.tree.revoked();	//失効の前に終わっていた。結果は、認証し直した要求にだけ見せる
	if (withheld) out.frames.push_back(ChainOutgoing{ waiting.to, ServiceFrameKind::error, {}, ChainError::unauthenticated });
	else send_pieces(waiting.to, ServiceFrameKind::response, restricted ? entry.tree.root_only_envelope() : entry.tree.envelope(waiting.after_seq), is_target, out);
	if (!is_target) return;
	if (withheld || entry.tree.finished()) {
		entry.target.reset();
		return;
	}
	entry.target->answered = true;
	entry.target->sent_seq = entry.tree.seq();
}

void ChainHost::answer_waiting(Entry& entry, std::int64_t now_ms, ChainHostOutput& out) {
	std::vector<Waiting> later;
	for (const Waiting& waiting : entry.waiting) {
		const bool ready = entry.tree.finished() || waiting.due_ms <= now_ms;
		if (ready && !blocked(waiting.to)) answer(entry, waiting, out);
		else later.push_back(waiting);
	}
	entry.waiting = std::move(later);
}

void ChainHost::push_changes(Entry& entry, std::int64_t now_ms, ChainHostOutput& out) {
	const bool nothing = !entry.target || !entry.target->answered || blocked(entry.target->to) || entry.target->sent_seq >= entry.tree.seq();
	if (nothing) {
		entry.push_due_ms.reset();
		return;
	}
	Target& target = *entry.target;
	const bool finished = entry.tree.finished();
	if (entry.subject_lost && !target.after_revoke) {
		if (!finished) return;	//終わったことだけを知らせる
		if (entry.tree.revoked()) send_pieces(target.to, ServiceFrameKind::push, entry.tree.root_only_envelope(), true, out);
		entry.target.reset();
		return;
	}
	if (!finished && entry.tree.urgent_seq() <= target.sent_seq) {
		if (!entry.push_due_ms) entry.push_due_ms = now_ms + options_.push_delay_ms;
		if (now_ms < *entry.push_due_ms) return;
	}
	entry.push_due_ms.reset();
	send_pieces(target.to, ServiceFrameKind::push, entry.tree.envelope(target.sent_seq), true, out);
	if (finished) entry.target.reset();
	else target.sent_seq = entry.tree.seq();
}

}
