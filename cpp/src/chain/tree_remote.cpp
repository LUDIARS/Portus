// Domain: service-chain
//ほかのサービスを呼ぶ単位と、その相手から写す行
#include <algorithm>

#include "portus/chain_tree.hpp"

namespace portus {

//相手の封筒が、この呼び出しのもので、渡した数に収まるか
bool ChainTree::accepts_rows(const Node& call, const ChainEnvelope& envelope) const {
	if (envelope.chain != chain_ || envelope.call != call.row.unit) return false;
	std::size_t added = 0;
	bool has_root = false;
	for (const ChainUnit& row : envelope.trace) {
		if (row.unit == call.row.unit) has_root = true;
		else if (!index_.contains(row.unit)) ++added;
	}
	if (envelope.state != ChainState::pending && !has_root) return false;
	return call.foreign_rows + added <= call.granted - 1;
}

//新しく付いた result と req を数える。入らないものは落とす
bool ChainTree::charge_new_values(ChainUnit& row, const ChainUnit* known) {
	bool fits = true;
	if (row.result && !(known && known->result) && !charge(*row.result)) {
		row.result.reset();
		fits = false;
	}
	if (row.req && !(known && known->req) && !charge(row.req->input)) {
		row.req.reset();
		fits = false;
	}
	return fits;
}

//行を木に写し、seq を自分の番号で付け直す。中身が変わらなければ番号を使わない
ChainChange ChainTree::copy_row(std::size_t call, ChainUnit row, const RowFilter& filter) {
	const std::uint64_t remote_seq = row.seq;
	const auto known = index_of(row.unit);
	if (known && (nodes_[*known].remote_seq >= remote_seq || is_terminal(nodes_[*known].row.status))) return ChainChange::ok;
	if (filter) filter(row);
	const bool had_result = known && nodes_[*known].row.result;
	const bool fits = charge_new_values(row, known ? &nodes_[*known].row : nullptr);
	const ChainChange change = fits ? ChainChange::ok : ChainChange::too_large;
	std::size_t index = 0;
	if (known) {
		index = *known;
	} else {
		Node node;
		node.row.unit = row.unit;
		node.parent = call;
		node.foreign = true;
		index = append(std::move(node));
		++nodes_[call].foreign_rows;
	}
	Node& node = nodes_[index];
	node.remote_seq = remote_seq;
	row.seq = node.row.seq;
	if (known && row == node.row) return change;
	const bool urgent = is_terminal(row.status) || (row.result && !had_result);
	node.row = std::move(row);
	touch(node, urgent);
	return change;
}

//相手が根の行だけで終わりを知らせたとき、残った行は確かめられないまま閉じる
void ChainTree::close_foreign_rows(std::size_t call, const ChainUnit& remote_root, std::int64_t now_ms) {
	const ChainProblem problem = remote_root.error.value_or(ChainProblem{ "interrupted", false, std::nullopt });
	for (std::size_t index = nodes_.size(); index-- > 0;) {
		Node& node = nodes_[index];
		if (!node.foreign || node.parent != call || is_terminal(node.row.status)) continue;
		const bool started = node.row.status == UnitStatus::running;
		node.row.status = started ? UnitStatus::failed : UnitStatus::skipped;
		if (started) {
			node.row.error = ChainProblem{ problem.kind, false, std::nullopt };
			node.row.effect = UnitEffect::unknown;
		}
		node.row.finished_at_ms = now_ms;
		touch(node, true);
	}
}

ChainChange ChainTree::observe(std::string_view unit, const ChainEnvelope& envelope, const RowFilter& filter, std::int64_t now_ms) {
	const auto index = index_of(unit);
	if (!index) return ChainChange::no_unit;
	if (nodes_[*index].granted == 0) return ChainChange::invalid;
	if (nodes_[*index].row.status != UnitStatus::running) return ChainChange::wrong_state;
	if (!accepts_rows(nodes_[*index], envelope)) return ChainChange::invalid;

	ChainChange change = ChainChange::ok;
	const ChainUnit* remote_root = nullptr;
	for (const ChainUnit& row : envelope.trace) {
		if (row.unit == unit) {
			remote_root = &row;
			continue;
		}
		if (copy_row(*index, row, filter) != ChainChange::ok) change = ChainChange::too_large;
	}

	//呼び出しの単位の行。名前・after・req・res は自分のもの、終わり方と結果は相手のもの
	const bool first = !nodes_[*index].row.res->observed;
	nodes_[*index].row.res->observed = true;
	if (envelope.state == ChainState::pending || !remote_root) {
		if (first) touch(nodes_[*index], false);
		return change;
	}
	close_foreign_rows(*index, *remote_root, now_ms);
	ChainUnit shown = nodes_[*index].row;
	shown.status = remote_root->status;
	shown.error = remote_root->error;
	shown.effect = remote_root->effect;
	shown.result = envelope.data;
	if (filter) filter(shown);
	if (shown.result && !charge(*shown.result)) {
		shown.result.reset();
		change = ChainChange::too_large;
	}
	nodes_[*index].row.result = std::move(shown.result);
	const bool by_cancel = stopping() && remote_root->status == UnitStatus::cancelled;
	end(*index, Outcome{ remote_root->status, std::move(shown.error), remote_root->effect, by_cancel }, now_ms);
	return change;
}

ChainChange ChainTree::refuse(std::string_view unit, std::uint16_t code, bool retryable, std::int64_t now_ms) {
	const auto index = index_of(unit);
	if (!index) return ChainChange::no_unit;
	Node& node = nodes_[*index];
	if (node.granted == 0) return ChainChange::invalid;
	if (node.row.status != UnitStatus::running) return ChainChange::wrong_state;
	node.row.res = UnitResponse{ true, code };
	end(*index, Outcome{ UnitStatus::failed, ChainProblem{ "refused", retryable, std::nullopt }, UnitEffect::none, false }, now_ms);
	return ChainChange::ok;
}

void keep_chain_outline(ChainUnit& unit) {
	unit.result.reset();
	unit.req.reset();
	unit.res.reset();
	if (unit.error) unit.error->retry_after_ms.reset();
}

}
