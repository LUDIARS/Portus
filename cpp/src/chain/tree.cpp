// Domain: service-chain
#include "portus/chain_tree.hpp"

#include <algorithm>

#include "value_size.hpp"

namespace portus {

ChainTree::ChainTree(std::string chain, std::string call, std::string name, const ChainTreeOptions& options)
	: chain_(std::move(chain))
	, call_(std::move(call))
	, options_(options) {
	Node node;
	node.row.unit = call_;
	node.row.name = std::move(name);
	const std::size_t index = append(std::move(node));
	touch(nodes_[index], false);
	queue_ready(index);
}

std::optional<std::size_t> ChainTree::index_of(std::string_view unit) const {
	const auto found = index_.find(unit);
	if (found == index_.end()) return std::nullopt;
	return found->second;
}

const ChainUnit* ChainTree::find(std::string_view unit) const {
	const auto index = index_of(unit);
	return index ? &nodes_[*index].row : nullptr;
}

std::size_t ChainTree::append(Node node) {
	const std::size_t index = nodes_.size();
	index_.emplace(node.row.unit, index);
	nodes_.push_back(std::move(node));
	return index;
}

void ChainTree::touch(Node& node, bool urgent) {
	node.row.seq = ++seq_;
	if (urgent) urgent_seq_ = seq_;
}

//大きさを数えて受け入れる。上限を超えるか、CBOR にできない値なら偽
bool ChainTree::charge(const Json& value) {
	const auto size = chain_detail::value_bytes(value, (std::min)(options_.max_value_bytes, options_.max_total_bytes - value_bytes_));
	if (!size) return false;
	value_bytes_ += *size;
	return true;
}

//相手に渡した分は、使われるまで残りに数えない。呼び出しが終わったら、使われた分だけを数える
std::size_t ChainTree::units_left() const {
	std::size_t used = nodes_.size();
	for (const Node& node : nodes_) {
		if (node.granted > 0 && !is_terminal(node.row.status)) used += node.granted - 1 - node.foreign_rows;
	}
	return options_.unit_limit > used ? options_.unit_limit - used : 0;
}

std::optional<std::size_t> ChainTree::call_limit(std::string_view unit) const {
	const auto index = index_of(unit);
	if (!index || nodes_[*index].granted == 0) return std::nullopt;
	return nodes_[*index].granted;
}

ChainTree::Added ChainTree::add(std::string_view parent, const UnitSpec& spec, std::int64_t now_ms) {
	const auto parent_index = index_of(parent);
	if (!parent_index) return { ChainChange::no_unit, {} };
	const Node& owner = nodes_[*parent_index];
	if (owner.foreign || owner.granted > 0) return { ChainChange::invalid, {} };
	if (is_terminal(owner.row.status) || owner.own_failure || owner.own_cancelled || stopping()) return { ChainChange::wrong_state, {} };
	const bool calls = spec.req.has_value();
	if (!chain_name_valid(spec.name) || (!spec.key.empty() && !chain_id_valid(spec.key)) || calls != (spec.call_unit_limit > 0)) return { ChainChange::invalid, {} };
	if (calls && !unit_request_valid(*spec.req)) return { ChainChange::invalid, {} };
	if (!spec.after.empty()) {
		const auto after = index_of(spec.after);
		if (!after || *after == 0 || nodes_[*after].foreign || nodes_[*after].parent != *parent_index) return { ChainChange::invalid, {} };
	}
	auto unit = chain_unit_child(owner.row.unit, owner.children.size() + 1);
	const std::size_t needed = calls ? spec.call_unit_limit : 1;
	if (!unit || needed > units_left()) {
		fail_over_limit(*parent_index, now_ms);
		return { ChainChange::limit, {} };
	}
	if (calls && !charge(spec.req->input)) return { ChainChange::too_large, {} };

	Node node;
	node.row.unit = *unit;
	node.row.name = spec.name;
	node.row.key = spec.key;
	node.row.after = spec.after;
	node.row.req = spec.req;
	node.parent = *parent_index;
	node.required = spec.required;
	node.stop_siblings_on_failure = spec.stop_siblings_on_failure;
	node.granted = spec.call_unit_limit;
	if (calls) node.row.res = UnitResponse{};
	const std::size_t index = append(std::move(node));
	nodes_[*parent_index].children.push_back(index);

	if (spec.start && is_ready(index)) {
		nodes_[index].row.status = UnitStatus::running;
		nodes_[index].row.started_at_ms = now_ms;
		touch(nodes_[index], false);
		return { ChainChange::ok, *unit };
	}
	touch(nodes_[index], false);
	//待つ相手がもう失敗していれば、足した時点で skipped になる
	if (misses_after(index)) stop(index, nodes_[*index_of(spec.after)].by_cancel, now_ms);
	else queue_ready(index);
	return { ChainChange::ok, *unit };
}

ChainChange ChainTree::start(std::string_view unit, std::int64_t now_ms) {
	const auto index = index_of(unit);
	if (!index) return ChainChange::no_unit;
	if (!is_ready(*index)) return ChainChange::wrong_state;
	Node& node = nodes_[*index];
	node.row.status = UnitStatus::running;
	node.row.started_at_ms = now_ms;
	touch(node, false);
	queue_ready_children(*index);
	return ChainChange::ok;
}

ChainChange ChainTree::set_result(std::string_view unit, Json result) {
	const auto index = index_of(unit);
	if (!index) return ChainChange::no_unit;
	Node& node = nodes_[*index];
	if (*index == 0 || node.foreign || node.granted > 0 || !result.is_object()) return ChainChange::invalid;
	if (node.row.status != UnitStatus::running || node.row.result) return ChainChange::wrong_state;
	if (!charge(result)) return ChainChange::too_large;
	node.row.result = std::move(result);
	touch(node, true);
	return ChainChange::ok;
}

ChainChange ChainTree::set_data(Json data, std::int64_t now_ms) {
	if (!data.is_object()) return ChainChange::invalid;
	if (finished()) return ChainChange::wrong_state;
	//置き換える前の分は、入れ替わってから返す
	const std::size_t before = value_bytes_;
	if (!charge(data)) return ChainChange::too_large;
	const std::size_t size = value_bytes_ - before;
	value_bytes_ -= data_bytes_;
	data_bytes_ = size;
	data_ = std::move(data);
	try_settle(0, now_ms);
	return ChainChange::ok;
}

ChainChange ChainTree::finish(std::string_view unit, std::int64_t now_ms, std::optional<UnitEffect> effect) {
	const auto index = index_of(unit);
	if (!index) return ChainChange::no_unit;
	Node& node = nodes_[*index];
	if (node.foreign || node.granted > 0) return ChainChange::invalid;
	if (node.row.status != UnitStatus::running || node.own_failure || node.own_cancelled) return ChainChange::wrong_state;
	node.own_done = true;
	node.own_effect = effect;
	try_settle(*index, now_ms);
	return ChainChange::ok;
}

ChainChange ChainTree::fail(std::string_view unit, ChainProblem problem, UnitEffect effect, std::int64_t now_ms) {
	const auto index = index_of(unit);
	if (!index) return ChainChange::no_unit;
	Node& node = nodes_[*index];
	if (node.foreign || !chain_problem_valid(problem)) return ChainChange::invalid;
	if (is_terminal(node.row.status) || node.own_failure) return ChainChange::wrong_state;
	node.own_failure = std::move(problem);
	node.own_effect = effect;
	skip_unstarted_children(*index, false, now_ms);
	try_settle(*index, now_ms);
	return ChainChange::ok;
}

ChainChange ChainTree::confirm_cancelled(std::string_view unit, UnitEffect effect, std::int64_t now_ms) {
	const auto index = index_of(unit);
	if (!index) return ChainChange::no_unit;
	Node& node = nodes_[*index];
	if (node.foreign) return ChainChange::invalid;
	if (node.row.status != UnitStatus::running || node.own_failure) return ChainChange::wrong_state;
	node.own_cancelled = true;
	node.own_effect = effect;
	skip_unstarted_children(*index, stopping(), now_ms);
	try_settle(*index, now_ms);
	return ChainChange::ok;
}

ChainEnvelope ChainTree::envelope(std::uint64_t after_seq) const {
	ChainEnvelope out{ chain_, call_, seq_, state(), data_, {} };
	for (const Node& node : nodes_) {
		if (node.row.seq > after_seq) out.trace.push_back(node.row);
	}
	std::sort(out.trace.begin(), out.trace.end(), [](const ChainUnit& a, const ChainUnit& b) { return a.seq < b.seq; });
	return out;
}

ChainEnvelope ChainTree::root_only_envelope() const {
	return ChainEnvelope{ chain_, call_, root().row.seq, state(), std::nullopt, { root().row } };
}

}
