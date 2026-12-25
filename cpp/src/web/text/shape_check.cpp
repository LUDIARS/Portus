// Domain: web-source
#include "portus/web/text/shape_check.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

#include "portus/text.hpp"

#include "portus/web/text/coerce.hpp"
#include "portus/web/text/pretty_json.hpp"
#include "portus/web/net/web_url.hpp"

namespace portus::web::js {

using portus::Json;

namespace {

constexpr double kMaxSafeInteger = 9007199254740991.0;
constexpr const char* kDatePattern = R"(/^\d{4}-\d{2}-\d{2}$/)";
constexpr const char* kUtcTimePattern =
	R"(/^(?:(?:\d\d[2468][048]|\d\d[13579][26]|\d\d0[48]|[02468][048]00|[13579][26]00)-02-29|\d{4}-(?:(?:0[13578]|1[02])-(?:0[1-9]|[12]\d|3[01])|(?:0[469]|11)-(?:0[1-9]|[12]\d|30)|(?:02)-(?:0[1-9]|1\d|2[0-8])))T(?:(?:[01]\d|2[0-3]):[0-5]\d:[0-5]\d(?:\.\d+)?(?:Z))$/)";

std::string type_name(const Json* value) {
	if (!value) return "undefined";
	if (value->is_null()) return "null";
	if (value->is_bool()) return "boolean";
	if (value->is_number()) return std::isfinite(value->as_number()) ? "number" : to_string(*value);
	if (value->is_string()) return "string";
	return value->is_array() ? "array" : "object";
}

bool is_digit(char c) {
	return c >= '0' && c <= '9';
}

//form の d は数字、ほかはその文字
bool has_form(std::string_view text, std::string_view form) {
	return std::ranges::equal(text, form, [](char c, char expected) { return expected == 'd' ? is_digit(c) : c == expected; });
}

unsigned number_in(std::string_view text, std::size_t at, std::size_t digits) {
	unsigned value = 0;
	for (const char c : text.substr(at, digits)) value = value * 10 + static_cast<unsigned>(c - '0');
	return value;
}

bool has_date_form(std::string_view text) {
	return has_form(text, "dddd-dd-dd");
}

bool is_calendar_date(std::string_view text) {
	if (!has_date_form(text)) return false;
	namespace chrono = std::chrono;
	return chrono::year_month_day(chrono::year(static_cast<int>(number_in(text, 0, 4))), chrono::month(number_in(text, 5, 2)), chrono::day(number_in(text, 8, 2))).ok();
}

bool is_utc_time(std::string_view text) {
	constexpr std::string_view kTimeForm = "Tdd:dd:dd";
	constexpr std::size_t kDateLength = 10;
	const std::size_t seconds_end = kDateLength + kTimeForm.size();
	if (text.size() <= seconds_end || text.back() != 'Z') return false;
	if (!is_calendar_date(text.substr(0, kDateLength)) || !has_form(text.substr(kDateLength, kTimeForm.size()), kTimeForm)) return false;
	if (number_in(text, 11, 2) > 23 || number_in(text, 14, 2) > 59 || number_in(text, 17, 2) > 59) return false;
	std::string_view fraction = text.substr(seconds_end, text.size() - seconds_end - 1);
	if (fraction.empty()) return true;
	if (fraction.front() != '.') return false;
	fraction.remove_prefix(1);
	return !fraction.empty() && std::ranges::all_of(fraction, is_digit);
}

std::size_t character_count(std::string_view utf8) {
	return static_cast<std::size_t>(std::ranges::count_if(utf8, [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

Json::Object format_issue(const char* format, const char* pattern) {
	return { { "origin", "string" }, { "code", "invalid_format" }, { "format", format }, { "pattern", pattern } };
}

}

Json::Array Spot::path() const {
	if (!parent_) return {};
	Json::Array path = parent_->path();
	path.push_back(name_);
	return path;
}

void ShapeChecker::add(Json::Object issue, const Spot& at, std::string message) {
	issue.emplace_back("path", at.path());
	issue.emplace_back("message", std::move(message));
	issues_.push_back(Json::from_members(std::move(issue)));
}

void ShapeChecker::add_wrong_type(const char* expected, const Spot& at) {
	const std::string received = type_name(at.value());
	Json::Object issue{ { "expected", expected }, { "code", "invalid_type" } };
	const bool is_infinite = at.value() && at.value()->is_number() && received != "number";
	if (is_infinite && std::string_view(expected) == "number") issue.emplace_back("received", received);
	add(std::move(issue), at, std::string("Invalid input: expected ") + expected + ", received " + received);
}

void ShapeChecker::check_length(std::size_t length, const TextLength& allowed, std::string_view origin, std::string_view unit, const Spot& at) {
	const auto refuse = [&](bool is_too_big, std::size_t limit) {
		add({ { "origin", std::string(origin) }, { "code", is_too_big ? "too_big" : "too_small" }, { is_too_big ? "maximum" : "minimum", limit }, { "inclusive", true } }, at,
			std::string(is_too_big ? "Too big" : "Too small") + ": expected " + std::string(origin) + " to have " + (is_too_big ? "<=" : ">=") + std::to_string(limit) + " " + std::string(unit));
	};
	if (length < allowed.min) refuse(false, allowed.min);
	if (length > allowed.max) refuse(true, allowed.max);
}

Json ShapeChecker::text(const Spot& at, TextLength length) {
	const Json* const value = at.value();
	if (!value || !value->is_string()) {
		add_wrong_type("string", at);
		//zod は、長さのある値 (配列) なら、種類が違っても長さを確かめる
		if (value && value->is_array()) check_length(value->items().size(), length, "array", "items", at);
		return {};
	}
	const std::string_view text = length.is_trimmed ? portus::ecma_trim(value->as_string()) : std::string_view(value->as_string());
	check_length(character_count(text), length, "string", "characters", at);
	return text;
}

Json ShapeChecker::number(const Spot& at, const NumberRule& rule) {
	const Json* const value = at.value();
	if (!value || !value->is_number() || !std::isfinite(value->as_number())) {
		add_wrong_type("number", at);
		return {};
	}
	const double number = value->as_number();
	if (rule.is_integer && std::trunc(number) != number) {
		add({ { "expected", "int" }, { "format", "safeint" }, { "code", "invalid_type" } }, at, "Invalid input: expected int, received number");
		return {};
	}
	if (rule.is_integer && std::fabs(number) > kMaxSafeInteger) {
		const bool is_too_big = number > 0;
		const Json limit = is_too_big ? kMaxSafeInteger : -kMaxSafeInteger;
		add({ { "code", is_too_big ? "too_big" : "too_small" }, { is_too_big ? "maximum" : "minimum", limit }, { "note", "Integers must be within the safe integer range." },
			{ "origin", "int" }, { "inclusive", true } }, at,
			std::string(is_too_big ? "Too big: expected int to be <=" : "Too small: expected int to be >=") + limit.dump());
	}
	const auto refuse = [&](bool is_too_big, double limit, bool is_inclusive) {
		add({ { "origin", "number" }, { "code", is_too_big ? "too_big" : "too_small" }, { is_too_big ? "maximum" : "minimum", limit }, { "inclusive", is_inclusive } }, at,
			std::string(is_too_big ? "Too big" : "Too small") + ": expected number to be " + (is_too_big ? "<" : ">") + (is_inclusive ? "=" : "") + Json(limit).dump());
	};
	if (rule.above && !(number > *rule.above)) refuse(false, *rule.above, false);
	if (rule.min && number < *rule.min) refuse(false, *rule.min, true);
	if (rule.max && number > *rule.max) refuse(true, *rule.max, true);
	return *value;
}

Json ShapeChecker::boolean(const Spot& at) {
	if (at.value() && at.value()->is_bool()) return *at.value();
	add_wrong_type("boolean", at);
	return {};
}

Json ShapeChecker::literal(const Spot& at, const Json& only) {
	if (at.value() && *at.value() == only) return only;
	add({ { "code", "invalid_value" }, { "values", Json::array({ only }) } }, at, "Invalid input: expected " + only.dump());
	return {};
}

Json ShapeChecker::choice(const Spot& at, std::initializer_list<std::string_view> options) {
	return choice(at, std::span(options.begin(), options.size()));
}

Json ShapeChecker::choice(const Spot& at, std::span<const std::string_view> options) {
	const Json* const value = at.value();
	if (value && value->is_string() && std::ranges::any_of(options, [&](std::string_view option) { return value->as_string() == option; })) return *value;
	Json values = Json::array();
	std::string shown;
	for (const std::string_view option : options) {
		values.push_back(option);
		shown += (shown.empty() ? "\"" : "|\"") + std::string(option) + "\"";
	}
	add({ { "code", "invalid_value" }, { "values", std::move(values) } }, at, "Invalid option: expected one of " + shown);
	return {};
}

Json ShapeChecker::date(const Spot& at) {
	const Json* const value = at.value();
	if (!value || !value->is_string()) {
		add_wrong_type("string", at);
		return {};
	}
	if (!has_date_form(value->as_string())) add(format_issue("regex", kDatePattern), at, std::string("Invalid string: must match pattern ") + kDatePattern);
	if (!is_calendar_date(value->as_string())) add({ { "code", "custom" } }, at, "invalid calendar date");
	return *value;
}

Json ShapeChecker::utc_time(const Spot& at) {
	const Json* const value = at.value();
	if (!value || !value->is_string()) {
		add_wrong_type("string", at);
		return {};
	}
	if (!is_utc_time(value->as_string())) add(format_issue("datetime", kUtcTimePattern), at, "Invalid ISO datetime");
	return *value;
}

Json ShapeChecker::web_url(const Spot& at, const char* refusal) {
	const Json* const value = at.value();
	if (!value || !value->is_string()) {
		add_wrong_type("string", at);
		return {};
	}
	std::string text(portus::ecma_trim(value->as_string()));
	const std::optional<net::WebUrl> url = net::parse_web_url(text);
	if (!url) add({ { "code", "invalid_format" }, { "format", "url" } }, at, "Invalid URL");
	if (!url || !net::is_http(*url)) add({ { "code", "custom" } }, at, refusal);
	std::erase_if(text, [](char c) { return c == '\t' || c == '\n' || c == '\r'; });
	return text;
}

bool ShapeChecker::object(const Spot& at) {
	if (at.value() && at.value()->is_object()) return true;
	add_wrong_type("object", at);
	return false;
}

bool ShapeChecker::array(const Spot& at) {
	if (at.value() && at.value()->is_array()) return true;
	add_wrong_type("array", at);
	return false;
}

std::string ShapeChecker::message() const {
	return pretty_json(Json(issues_));
}

}
