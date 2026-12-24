// Domain: service-chain
#include "portus/chain_unit_id.hpp"

#include <algorithm>

namespace portus {

namespace {

constexpr std::size_t kMaxDigits = 3;
constexpr std::size_t kMaxIdBytes = 96;
constexpr std::size_t kMaxNameBytes = 48;

bool is_digit(char c) {
	return c >= '0' && c <= '9';
}

bool is_lower(char c) {
	return c >= 'a' && c <= 'z';
}

bool is_alnum(char c) {
	return is_digit(c) || is_lower(c) || (c >= 'A' && c <= 'Z');
}

bool is_number(std::string_view text) {
	return !text.empty() && text.size() <= kMaxDigits && text[0] != '0' && std::all_of(text.begin(), text.end(), is_digit);
}

//先頭の番号を切り出し、rest を次の番号へ進める
unsigned take_number(std::string_view& rest) {
	const std::size_t end = (std::min)(rest.find('.'), rest.size());
	unsigned value = 0;
	for (const char c : rest.substr(0, end)) value = value * 10 + static_cast<unsigned>(c - '0');
	rest.remove_prefix((std::min)(end + 1, rest.size()));
	return value;
}

}

bool chain_unit_valid(std::string_view unit) {
	if (unit.substr(0, 1) != "1") return false;
	unit.remove_prefix(1);
	std::size_t depth = 1;
	while (!unit.empty()) {
		if (unit[0] != '.' || ++depth > kChainMaxDepth) return false;
		unit.remove_prefix(1);
		const std::size_t end = (std::min)(unit.find('.'), unit.size());
		if (!is_number(unit.substr(0, end))) return false;
		unit.remove_prefix(end);
	}
	return true;
}

std::size_t chain_unit_depth(std::string_view unit) {
	return 1 + static_cast<std::size_t>(std::count(unit.begin(), unit.end(), '.'));
}

std::string_view chain_unit_parent(std::string_view unit) {
	const std::size_t dot = unit.rfind('.');
	return dot == std::string_view::npos ? std::string_view() : unit.substr(0, dot);
}

unsigned chain_unit_number(std::string_view unit) {
	std::string_view last = unit.substr(unit.rfind('.') + 1);
	return take_number(last);
}

bool chain_unit_is_under(std::string_view unit, std::string_view ancestor) {
	return unit.size() > ancestor.size() && unit.substr(0, ancestor.size()) == ancestor && unit[ancestor.size()] == '.';
}

bool chain_unit_before(std::string_view a, std::string_view b) {
	while (!a.empty() && !b.empty()) {
		const unsigned left = take_number(a);
		const unsigned right = take_number(b);
		if (left != right) return left < right;
	}
	return a.empty() && !b.empty();
}

std::optional<std::string> chain_unit_child(std::string_view parent, std::size_t number) {
	if (number < 1 || number > kChainMaxChildren || chain_unit_depth(parent) >= kChainMaxDepth) return std::nullopt;
	return std::string(parent) + "." + std::to_string(number);
}

bool chain_id_valid(std::string_view id) {
	return !id.empty() && id.size() <= kMaxIdBytes && is_alnum(id[0])
		&& std::all_of(id.begin(), id.end(), [](char c) { return is_alnum(c) || c == '.' || c == '_' || c == '-'; });
}

bool chain_name_valid(std::string_view name) {
	return !name.empty() && name.size() <= kMaxNameBytes && is_lower(name[0])
		&& std::all_of(name.begin(), name.end(), [](char c) { return is_lower(c) || is_digit(c) || c == '-'; });
}

}
