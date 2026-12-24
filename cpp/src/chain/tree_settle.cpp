// Domain: service-chain
//単位が終端になる条件と、その伝わり方
#include <algorithm>

#include "portus/chain_tree.hpp"

namespace portus {

namespace {

//後ろの単位を始めてよい終わり方か
bool lets_next_start(UnitStatus status, bool required) {
	return status == UnitStatus::succeeded || (!required && status != UnitStatus::skipped);
}

UnitEffect merge(UnitEffect a, UnitEffect b) {
	if (a == b) return a;
	if (a == UnitEffect::unknown || b == UnitEffect::unknown) return UnitEffect::unknown;
	return UnitEffect::partial;
}

}

//自分の分の作業が、まだ動いているか
bool ChainTree::own_part_open(std::size_t index) const {
	const Node& node = nodes_[index];
	if (node.own_failure || node.own_cancelled) return false;
	return !node.own_done || (index == 0 && !data_);
}

bool ChainTree::is_ready(std::size_t index) const {
	const Node& node = nodes_[index];
	if (node.foreign || node.own_failure || node.row.status != UnitStatus::accepted || stopping()) return false;
	if (index == 0) return true;
	const Node& parent = nodes_[node.parent];
	if (parent.row.status != UnitStatus::running || parent.own_failure || parent.own_cancelled) return false;
	if (node.row.after.empty()) return true;
	const Node& after = nodes_[index_.at(node.row.after)];
	return is_terminal(after.row.status) && lets_next_start(after.row.status, after.required);
}

bool ChainTree::misses_after(std::size_t index) const {
	const Node& node = nodes_[index];
	if (node.row.after.empty()) return false;
	const Node& after = nodes_[index_.at(node.row.after)];
	return is_terminal(after.row.status) && !lets_next_start(after.row.status, after.required);
}

void ChainTree::queue_ready(std::size_t index) {
	if (is_ready(index)) ready_.push_back(index);
}

void ChainTree::queue_ready_children(std::size_t index) {
	for (const std::size_t child : nodes_[index].children) queue_ready(child);
}

std::vector<std::string> ChainTree::take_ready() {
	std::vector<std::string> out;
	for (const std::size_t index : ready_) {
		if (is_ready(index)) out.push_back(nodes_[index].row.unit);
	}
	ready_.clear();
	return out;
}

void ChainTree::end(std::size_t index, Outcome outcome, std::int64_t now_ms) {
	Node& node = nodes_[index];
	if (is_terminal(node.row.status)) return;
	//相手から写した行を残したまま、呼び出しの単位を終えない
	if (node.granted > 0 && !closing_) close_foreign_rows(index, outcome.error ? outcome.error->kind : "interrupted", now_ms);
	node.row.status = outcome.status;
	node.row.error = std::move(outcome.error);
	node.row.effect = outcome.effect;
	node.row.finished_at_ms = now_ms;
	node.by_cancel = outcome.by_cancel;
	touch(node, true);
	if (index != 0 && !closing_) child_ended(index, now_ms);
}

void ChainTree::child_ended(std::size_t index, std::int64_t now_ms) {
	const UnitStatus status = nodes_[index].row.status;
	const bool required = nodes_[index].required;
	const bool by_cancel = nodes_[index].by_cancel;
	const std::size_t parent = nodes_[index].parent;
	//end は木に単位を足さないので、children の並びは途中で変わらない
	for (const std::size_t sibling : nodes_[parent].children) {
		if (nodes_[sibling].row.after != nodes_[index].row.unit || nodes_[sibling].row.status != UnitStatus::accepted) continue;
		if (lets_next_start(status, required)) queue_ready(sibling);
		else stop(sibling, by_cancel, now_ms);	//下に足してあった単位から順に skipped になる
	}
	const bool failed = required && status != UnitStatus::succeeded && status != UnitStatus::skipped;
	if (failed && nodes_[parent].stop_siblings_on_failure) {
		for (const std::size_t sibling : nodes_[parent].children) stop(sibling, false, now_ms);
	}
	try_settle(parent, now_ms);
}

//残った副作用。effect を書かずに成功した単位は、読むだけの操作でなければ分からないものとして数える
UnitEffect ChainTree::effect_of(const Node& node) const {
	const UnitEffect unwritten = options_.read_only ? UnitEffect::none : UnitEffect::unknown;
	std::optional<UnitEffect> total = node.own_effect;
	for (const std::size_t index : node.children) {
		const Node& child = nodes_[index];
		if (child.row.status == UnitStatus::skipped) continue;
		const UnitEffect effect = child.row.effect.value_or(unwritten);
		total = total ? merge(*total, effect) : effect;
	}
	return total.value_or(UnitEffect::none);
}

ChainTree::Outcome ChainTree::outcome_of(const Node& node) const {
	bool child_missed = false;
	bool stopped_by_cancel = node.own_cancelled && stopping();
	for (const std::size_t index : node.children) {
		const Node& child = nodes_[index];
		if (child.required && child.row.status != UnitStatus::succeeded) child_missed = true;
		if (child.by_cancel) stopped_by_cancel = true;
	}
	//自分の分の失敗はその単位の行に残し、取消のために止めた単位があったことを親へ伝える。根なら cancelled にする
	const bool is_root = node.row.unit == call_;
	if (node.own_failure && !(is_root && stopped_by_cancel)) return Outcome{ UnitStatus::failed, node.own_failure, effect_of(node), stopped_by_cancel };
	if (!child_missed && !node.own_cancelled && !node.own_failure) return Outcome{ UnitStatus::succeeded, std::nullopt, node.own_effect, false };
	//根の取消のために止めたか始めなかった単位があれば cancelled。そうでなければ、子の失敗か、この単位だけの取消
	if (stopped_by_cancel || !child_missed) return Outcome{ UnitStatus::cancelled, std::nullopt, effect_of(node), stopped_by_cancel };
	return Outcome{ UnitStatus::failed, ChainProblem{ "child-failed", false, std::nullopt }, effect_of(node), false };
}

void ChainTree::try_settle(std::size_t index, std::int64_t now_ms) {
	const Node& node = nodes_[index];
	if (is_terminal(node.row.status) || closing_) return;
	if (!node.own_done && !node.own_cancelled && !node.own_failure) return;
	const bool children_ended = std::all_of(node.children.begin(), node.children.end(), [&](std::size_t child) { return is_terminal(nodes_[child].row.status); });
	if (!children_ended) return;
	Outcome outcome = outcome_of(node);
	if (index == 0 && revoked_) outcome = Outcome{ UnitStatus::failed, ChainProblem{ "subject-revoked", false, std::nullopt }, effect_of(node), false };
	//根の成功は data が揃うまで待つ
	else if (index == 0 && outcome.status == UnitStatus::succeeded && !data_) return;
	end(index, std::move(outcome), now_ms);
}

void ChainTree::skip_unstarted_children(std::size_t index, bool by_cancel, std::int64_t now_ms) {
	for (const std::size_t child : nodes_[index].children) {
		if (nodes_[child].row.status == UnitStatus::accepted) stop(child, by_cancel, now_ms);
	}
}

void ChainTree::fail_over_limit(std::size_t parent, std::int64_t now_ms) {
	const UnitEffect effect = options_.read_only ? UnitEffect::none : UnitEffect::unknown;
	(void)fail(nodes_[parent].row.unit, ChainProblem{ "unit-limit", false, std::nullopt }, effect, now_ms);
}

}
