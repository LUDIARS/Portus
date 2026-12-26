// Domain: service-chain
//取消・期限・失効・再起動で、木を止める
#include <algorithm>
#include <utility>

#include "portus/chain_tree.hpp"

namespace portus {

void ChainTree::tell_stop(std::size_t index) {
	if (nodes_[index].stop_told) return;
	nodes_[index].stop_told = true;
	stops_.push_back(index);
}

//子から先に止める。始めていない単位は skipped、動いている単位は知らせて、止まるのを待つ
void ChainTree::stop(std::size_t index, bool by_cancel, std::int64_t now_ms) {
	if (is_terminal(nodes_[index].row.status)) return;
	for (const std::size_t child : nodes_[index].children) stop(child, by_cancel, now_ms);
	const UnitStatus status = nodes_[index].row.status;	//子が終わって、もう終端になっていることがある
	if (status == UnitStatus::accepted && index != 0) end(index, Outcome{ UnitStatus::skipped, std::nullopt, std::nullopt, by_cancel }, now_ms);
	else if (status == UnitStatus::running && own_part_open(index)) tell_stop(index);
}

void ChainTree::cancel(std::int64_t now_ms) {
	if (finished() || cancel_requested_) return;
	cancel_requested_ = true;
	stop(0, true, now_ms);
	if (root().row.status == UnitStatus::accepted) end(0, Outcome{ UnitStatus::cancelled, std::nullopt, UnitEffect::none, true }, now_ms);
}

void ChainTree::revoke(std::int64_t now_ms) {
	if (finished() || revoked_) return;
	revoked_ = true;
	stop(0, true, now_ms);
	if (root().row.status == UnitStatus::accepted) root().own_cancelled = true;
	try_settle(0, now_ms);
}

void ChainTree::expire(std::int64_t now_ms) {
	if (finished()) return;
	close_all(UnitStatus::timed_out, std::nullopt, now_ms);
}

//足した順の逆にたどると、子は必ず親より先になる
void ChainTree::close_all(UnitStatus status, const std::optional<ChainProblem>& problem, std::int64_t now_ms) {
	closing_ = true;
	for (std::size_t index = nodes_.size(); index-- > 0;) {
		const Node& node = nodes_[index];
		if (is_terminal(node.row.status)) continue;
		const bool started = node.row.status == UnitStatus::running;
		if (started && !node.foreign && own_part_open(index)) tell_stop(index);
		if (!started && index != 0) {
			end(index, Outcome{ UnitStatus::skipped, std::nullopt, std::nullopt, false }, now_ms);
			continue;
		}
		//自分の分が動いていたか、相手の単位なら、止まったことを確かめられない
		const bool unsure = started && (node.foreign || own_part_open(index));
		Outcome outcome{ status, problem, unsure ? UnitEffect::unknown : effect_of(node), false };
		//失効した根は、期限で打ち切っても subject-revoked で知らせる
		if (index == 0 && revoked_) {
			outcome.status = UnitStatus::failed;
			outcome.error = ChainProblem{ "subject-revoked", false, std::nullopt };
		}
		end(index, std::move(outcome), now_ms);
	}
	closing_ = false;
	ready_.clear();
}

std::vector<std::string> ChainTree::take_stops() {
	std::vector<std::string> out;
	for (const std::size_t index : stops_) out.push_back(nodes_[index].row.unit);
	stops_.clear();
	return out;
}

//封筒から分からないことに左右される木は続けない
//  ほかのサービスを呼んでいる途中 (渡した数が分からない)、成功していない単位がもうある (必須だったか、止めている途中だったかが分からない)
bool ChainTree::can_resume() const {
	return std::none_of(nodes_.begin(), nodes_.end(), [&](const Node& node) {
		const UnitStatus status = node.row.status;
		if (!is_terminal(status)) return node.row.req.has_value();
		return status != UnitStatus::succeeded && !is_terminal(nodes_[node.parent].row.status);
	});
}

void ChainTree::resume() {
	options_.unit_limit = nodes_.size();
	for (std::size_t index = 0; index < nodes_.size(); ++index) queue_ready(index);
}

bool ChainTree::continue_from(const ChainEnvelope& saved) {
	if (saved.chain != chain_ || saved.call != call_) return false;
	std::vector<bool> kept(nodes_.size());
	for (const ChainUnit& row : saved.trace) {
		const auto index = index_of(row.unit);
		if (!index) return false;
		ChainUnit& mine = nodes_[*index].row;
		if (mine.name != row.name || mine.key != row.key) return false;
		const std::uint64_t made = std::exchange(mine.seq, row.seq);
		//終わった単位の行は、相手がもう持っていれば読み直されない。値や時刻が少し違っても、番号は変えない
		if (is_terminal(row.status) && mine.status != row.status) return false;
		kept[*index] = is_terminal(row.status) || mine == row;
		if (!kept[*index]) mine.seq = made;
	}
	std::vector<ChainUnit*> newer;
	for (std::size_t index = 0; index < nodes_.size(); ++index) {
		if (!kept[index]) newer.push_back(&nodes_[index].row);
	}
	std::sort(newer.begin(), newer.end(), [](const ChainUnit* a, const ChainUnit* b) { return a->seq < b->seq; });
	seq_ = saved.seq;
	for (ChainUnit* row : newer) row->seq = ++seq_;
	urgent_seq_ = seq_;
	return true;
}

std::optional<ChainTree> ChainTree::restore(const ChainEnvelope& saved, const ChainTreeOptions& options, std::int64_t now_ms, ChainRestore how) {
	ChainTree tree;
	tree.chain_ = saved.chain;
	tree.call_ = saved.call;
	tree.options_ = options;
	tree.data_ = saved.data;
	//親を先に入れる
	std::map<std::string_view, const ChainUnit*, bool (*)(std::string_view, std::string_view)> rows(chain_unit_before);
	for (const ChainUnit& row : saved.trace) rows.emplace(row.unit, &row);
	if (rows.empty() || rows.begin()->first != saved.call) return std::nullopt;
	for (const auto& [unit, row] : rows) {
		Node node;
		node.row = *row;
		if (unit != saved.call) {
			//相手から写した行は、親の行が届く前のことがある。いちばん近い祖先の下に置く
			std::string_view ancestor = chain_unit_parent(unit);
			while (!ancestor.empty() && !tree.index_of(ancestor)) ancestor = chain_unit_parent(ancestor);
			if (ancestor.empty()) return std::nullopt;
			node.parent = *tree.index_of(ancestor);
		}
		const std::size_t parent = node.parent;
		const std::size_t index = tree.append(std::move(node));
		if (index != 0) tree.nodes_[parent].children.push_back(index);
		for (const auto& value : { row->result, row->req ? std::optional<Json>(row->req->input) : std::nullopt }) {
			if (value && !tree.charge(*value)) return std::nullopt;
		}
	}
	const std::size_t rows_bytes = tree.value_bytes_;
	if (saved.data && !tree.charge(*saved.data)) return std::nullopt;
	tree.data_bytes_ = tree.value_bytes_ - rows_bytes;
	tree.seq_ = saved.seq;
	tree.urgent_seq_ = saved.seq;
	if (!tree.finished() && how == ChainRestore::resume && tree.can_resume()) {
		tree.resume();
	} else if (!tree.finished()) {
		tree.close_all(UnitStatus::failed, ChainProblem{ "interrupted", false, std::nullopt }, now_ms);
		tree.stops_.clear();	//止める作業は、前のプロセスと一緒に無くなっている
	}
	return tree;
}

}
