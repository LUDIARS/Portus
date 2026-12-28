// Domain: service-chain
//答えと push を、いつ、誰に、何を送るか
#include <algorithm>

#include "portus/chain_host.hpp"

namespace portus {

//木が変わったか、時刻が来たときに呼ぶ。送れるものをすべて送る
void ChainHost::advance(Entries::iterator at, std::int64_t now_ms, ChainHostOutput& out) {
	Entry& entry = at->second;
	check_subject(at, now_ms);
	note_progress(at, now_ms);
	if (entry.tree.has_stops()) out.check.push_back(at->first);
	if (unsaved(entry) && !entry.saving) out.save.push_back(at->first);
	if (shown_seq(entry) > 0) {
		answer_waiting(entry, now_ms, out);
		push_changes(entry, now_ms, out);
	}
	unlink_idle(at);
	set_timer(at);
}

//送る直前に、利用者の証明が失効していないことを確かめる。失効の後に認証し直した要求があれば、また確かめる
void ChainHost::check_subject(Entries::iterator at, std::int64_t now_ms) {
	const Entry& entry = at->second;
	if (entry.subject.empty() || !options_.subject_valid) return;
	const bool renewed = (entry.target && entry.target->after_revoke)
		|| std::any_of(entry.waiting.begin(), entry.waiting.end(), [](const Waiting& waiting) { return waiting.after_revoke; });
	if (entry.subject_lost && !renewed) return;
	if (!options_.subject_valid(entry.subject)) lose_subject(at, now_ms);
}

void ChainHost::note_progress(Entries::iterator at, std::int64_t now_ms) {
	Entry& entry = at->second;
	count_bytes(at);
	if (!entry.tree.finished() || entry.finished_at_ms) return;
	entry.finished_at_ms = now_ms;
	--active_;
	--usage_.at(at->first.service).active;
}

std::uint64_t ChainHost::shown_seq(const Entry& entry) {
	if (!entry.operation.durable) return entry.tree.seq();
	return entry.saved ? entry.saved->envelope.seq : 0;
}

std::uint64_t ChainHost::shown_urgent_seq(const Entry& entry) {
	return entry.operation.durable ? entry.saved->urgent_seq : entry.tree.urgent_seq();
}

bool ChainHost::shown_finished(const Entry& entry) {
	return entry.operation.durable ? entry.saved->envelope.state != ChainState::pending : entry.tree.finished();
}

ChainEnvelope ChainHost::shown_envelope(const Entry& entry, std::uint64_t after_seq) {
	if (!entry.operation.durable) return entry.tree.envelope(after_seq);
	ChainEnvelope out = entry.saved->envelope;
	std::erase_if(out.trace, [&](const ChainUnit& unit) { return unit.seq <= after_seq; });
	return out;
}

ChainEnvelope ChainHost::shown_root(const Entry& entry) {
	if (!entry.operation.durable) return entry.tree.root_only_envelope();
	ChainEnvelope out = entry.saved->envelope;
	std::erase_if(out.trace, [&](const ChainUnit& unit) { return unit.unit != out.call; });
	out.seq = out.trace.front().seq;
	out.data.reset();
	return out;
}

//届け先を外す。答えがまだなら、その要求は waiting に残っていて、答えたときに番号を使い終わる
void ChainHost::clear_target(Entry& entry, ChainHostOutput& out) const {
	if (entry.target && entry.target->answered) out.released.push_back(entry.target->to);
	entry.target.reset();
	entry.push_due_ms.reset();
}

//rest が偽なら最初の 1 つだけを送る (残りは、今の届け先が別に受け取る)
void ChainHost::send_pieces(const ChainDestination& to, ServiceFrameKind first, ChainEnvelope envelope, bool rest, ChainHostOutput& out) const {
	const auto pieces = split_chain_envelope(std::move(envelope), to.encoding, options_.max_body_bytes);
	for (std::size_t i = 0; i < pieces.size() && (i == 0 || rest); ++i) {
		const ServiceFrameKind kind = i == 0 ? first : ServiceFrameKind::push;
		out.frames.push_back(ChainOutgoing{ to, kind, encode_chain_envelope(pieces[i], to.encoding), std::nullopt, pieces[i].state != ChainState::pending });
	}
}

void ChainHost::answer(Entry& entry, const Waiting& waiting, ChainHostOutput& out) const {
	const bool is_target = entry.target && entry.target->to == waiting.to;
	const bool restricted = entry.subject_lost && !waiting.after_revoke;
	const bool withheld = restricted && !entry.tree.revoked();	//失効の前に終わっていた。結果は、認証し直した要求にだけ見せる
	const bool root_only = restricted || entry.values_lost;
	if (withheld) out.frames.push_back(ChainOutgoing{ waiting.to, ServiceFrameKind::error, {}, ChainError::unauthenticated });
	else send_pieces(waiting.to, ServiceFrameKind::response, root_only ? shown_root(entry) : shown_envelope(entry, waiting.after_seq), is_target, out);
	if (!is_target) {
		out.released.push_back(waiting.to);
		return;
	}
	entry.target->answered = true;
	entry.target->sent_seq = shown_seq(entry);
	if (withheld || shown_finished(entry)) clear_target(entry, out);
}

void ChainHost::answer_waiting(Entry& entry, std::int64_t now_ms, ChainHostOutput& out) {
	std::vector<Waiting> later;
	for (const Waiting& waiting : entry.waiting) {
		const bool ready = shown_finished(entry) || waiting.due_ms <= now_ms;
		if (ready && !blocked(waiting.to)) answer(entry, waiting, out);
		else later.push_back(waiting);
	}
	entry.waiting = std::move(later);
}

void ChainHost::push_changes(Entry& entry, std::int64_t now_ms, ChainHostOutput& out) {
	const bool nothing = !entry.target || !entry.target->answered || blocked(entry.target->to) || entry.target->sent_seq >= shown_seq(entry);
	const bool finished = shown_finished(entry);
	const bool restricted = entry.subject_lost && entry.target && !entry.target->after_revoke;
	if (nothing || (restricted && !finished)) {	//失効したら、終わったことだけを知らせる
		entry.push_due_ms.reset();
		return;
	}
	Target& target = *entry.target;
	if (restricted) {
		//失効の前に終わっていたら何も送れない。呼ぶ側は、待つ時刻を過ぎてから ReadChain で確かめる
		if (entry.tree.revoked()) send_pieces(target.to, ServiceFrameKind::push, shown_root(entry), true, out);
		clear_target(entry, out);
		return;
	}
	if (!finished && shown_urgent_seq(entry) <= target.sent_seq) {
		if (!entry.push_due_ms) entry.push_due_ms = now_ms + options_.push_delay_ms;
		if (now_ms < *entry.push_due_ms) return;
	}
	entry.push_due_ms.reset();
	send_pieces(target.to, ServiceFrameKind::push, shown_envelope(entry, target.sent_seq), true, out);
	target.sent_seq = shown_seq(entry);
	if (finished) clear_target(entry, out);
}

}
