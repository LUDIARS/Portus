// Domain: foundation-runtime
#include "json_object_builder.hpp"

#include <utility>

namespace portus::detail {

JsonObjectBuilder::JsonObjectBuilder() : index_(Order{ &members_ }) {}

JsonObjectBuilder::Slot JsonObjectBuilder::locate(std::string_view key) {
	const std::size_t hash = std::hash<std::string_view>{}(key);
	const Index::iterator at = index_.lower_bound(Probe{ hash, key });	//(ハッシュ, キー) の順で key 以上の最初のもの。無ければ key はその直前に入る
	if (at != index_.end() && at->hash == hash && std::string_view(members_[at->at].first) == key) return { &members_[at->at].second, at, hash };
	return { nullptr, at, hash };
}

void JsonObjectBuilder::append_at(const Slot& slot, std::string key, Json value) {
	members_.emplace_back(std::move(key), std::move(value));
	try {
		index_.emplace_hint(slot.hint, Entry{ slot.hash, members_.size() - 1 });	//挿入位置が正しいので、たどり直さない
	} catch (...) {
		members_.pop_back();	//索引に載らないメンバーを残さない
		throw;
	}
}

void JsonObjectBuilder::set(std::string key, Json value) {
	const Slot slot = locate(key);
	if (slot.existing) {
		*slot.existing = std::move(value);
		return;
	}
	append_at(slot, std::move(key), std::move(value));
}

Json JsonObjectBuilder::take() {
	index_.clear();
	return Json::from_members(std::move(members_));
}

}
