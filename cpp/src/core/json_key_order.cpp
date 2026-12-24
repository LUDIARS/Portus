// Domain: foundation-runtime
#include "json_key_order.hpp"

#include <algorithm>
#include <utility>

namespace portus::detail {

namespace {

//配列添字は 2^32 - 1 未満 (ECMA-262 の array index)。4294967295 は普通のキーとして書いた順に並ぶ
constexpr std::uint64_t kMaxArrayIndex = 4294967294u;
constexpr std::size_t kMaxArrayIndexDigits = 10;

}

std::optional<std::uint32_t> array_index_key(std::string_view key) {
	if (key.empty() || key.size() > kMaxArrayIndexDigits) return std::nullopt;
	if (key.size() > 1 && key.front() == '0') return std::nullopt;	//"01" は正規の表記ではない
	std::uint64_t value = 0;
	for (const char c : key) {
		if (c < '0' || c > '9') return std::nullopt;
		value = value * 10 + static_cast<std::uint64_t>(c - '0');	//10 桁までなので溢れない
	}
	if (value > kMaxArrayIndex) return std::nullopt;
	return static_cast<std::uint32_t>(value);
}

bool has_array_index_key(const Json::Object& members) {
	return std::any_of(members.begin(), members.end(), [](const Json::Member& m) { return array_index_key(m.first).has_value(); });
}

std::vector<std::size_t> js_key_order(const Json::Object& members) {
	std::vector<std::pair<std::uint32_t, std::size_t>> indexed;
	std::vector<std::size_t> named;
	named.reserve(members.size());
	for (std::size_t i = 0; i < members.size(); ++i) {
		if (const std::optional<std::uint32_t> index = array_index_key(members[i].first)) indexed.emplace_back(*index, i);
		else named.push_back(i);
	}
	//同じキーが重複していても (from_members の前提違反) 順が決まるよう、書いた位置でも並べる
	std::sort(indexed.begin(), indexed.end());

	std::vector<std::size_t> order;
	order.reserve(members.size());
	for (const auto& entry : indexed) order.push_back(entry.second);
	order.insert(order.end(), named.begin(), named.end());
	return order;
}

}
