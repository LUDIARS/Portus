// Domain: service-chain
#include "message_fields.hpp"

#include <algorithm>
#include <cmath>

#include "portus/text.hpp"
#include "portus/util.hpp"

namespace portus::chain_detail {

void Problem::set(std::string_view path, std::string_view reason) {
	if (!text_.empty()) return;
	text_ = std::string(path) + ": " + std::string(reason);
}

Fields::Fields(const Json& json, std::string path, std::initializer_list<std::string_view> known, Problem& problem)
	: json_(json)
	, path_(std::move(path))
	, problem_(problem) {
	if (!json.is_object()) {
		problem_.set(path_, "not a map");
		return;
	}
	//キー名は相手の入力なので、理由に写さない
	const bool all_known = std::all_of(json.members().begin(), json.members().end(), [&](const Json::Member& member) {
		return std::find(known.begin(), known.end(), member.first) != known.end();
	});
	if (!all_known) problem_.set(path_, "unknown key");
}

std::string Fields::path_of(std::string_view key) const {
	return path_ + "." + std::string(key);
}

const Json& Fields::required(std::string_view key) {
	const Json* value = find(key);
	if (value) return *value;
	fail(key, "missing");
	return json_.at(key);	//無い key は null
}

std::string Fields::text(std::string_view key, TextRule rule) {
	const Json& value = required(key);
	if (!value.is_string() || !rule(value.as_string())) fail(key, "not a valid text");
	return value.as_string();
}

std::string Fields::optional_text(std::string_view key, TextRule rule) {
	return find(key) ? text(key, rule) : std::string();
}

std::int64_t Fields::integer(std::string_view key, std::int64_t least, std::int64_t most) {
	const Json& value = required(key);
	const double number = value.as_number(std::nan(""));
	//NaN はどの比較も偽。most は 2^53 - 1 以下なので double との比較は正確
	const bool valid = number >= static_cast<double>(least) && number <= static_cast<double>(most) && std::trunc(number) == number;
	if (valid) return static_cast<std::int64_t>(number);
	fail(key, "not an integer in range");
	return least;
}

std::optional<std::int64_t> Fields::optional_integer(std::string_view key, std::int64_t least, std::int64_t most) {
	if (!find(key)) return std::nullopt;
	return integer(key, least, most);
}

bool Fields::boolean(std::string_view key) {
	const Json& value = required(key);
	if (!value.is_bool()) fail(key, "not a boolean");
	return value.as_bool();
}

std::optional<std::int64_t> Fields::optional_time(std::string_view key) {
	const Json* value = find(key);
	if (!value) return std::nullopt;
	const auto time = value->is_string() ? parse_iso8601_ms(value->as_string()) : std::nullopt;
	//ISO 8601 のほかの書き方を通さないよう、書き直して同じ文字列になるものだけを受ける
	if (!time || iso_time(*time) != value->as_string()) {
		fail(key, "not a UTC time with milliseconds");
		return std::nullopt;
	}
	return time;
}

std::optional<Json> Fields::optional_map(std::string_view key) {
	const Json* value = find(key);
	if (!value) return std::nullopt;
	if (!value->is_object()) fail(key, "not a map");
	return *value;
}

}
