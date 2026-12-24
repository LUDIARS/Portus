// Domain: foundation-runtime
#include "json_parse_meter.hpp"

#include <lorica/checked_size.hpp>
#include <lorica/input_budget.hpp>

namespace portus::detail {

const char* json_limit_text(JsonLimit limit) noexcept {
	switch (limit) {
	case JsonLimit::bytes: return "too large";
	case JsonLimit::values: return "too many values";
	case JsonLimit::depth: return "too deep";
	case JsonLimit::budget: return "budget exhausted";
	}
	return "limit exceeded";
}

JsonParseMeter::JsonParseMeter(const JsonParseLimits& limits) noexcept
	: max_depth_(limits.max_depth), max_values_(limits.max_values), budget_(limits.budget) {}

std::optional<JsonLimit> JsonParseMeter::admit_depth(std::size_t depth) const noexcept {
	if (depth > max_depth_) return JsonLimit::depth;
	if (budget_ && !budget_->permits_depth(depth)) return JsonLimit::depth;
	return std::nullopt;
}

std::optional<JsonLimit> JsonParseMeter::admit_value() noexcept {
	if (values_ >= max_values_) return JsonLimit::values;
	if (const std::optional<JsonLimit> hit = charge(0, 1, 0)) return hit;
	++values_;	//値の数は入力の長さを超えないので溢れない
	return std::nullopt;
}

std::optional<JsonLimit> JsonParseMeter::admit_text(std::size_t source_bytes) noexcept {
	if (!budget_) return std::nullopt;
	const std::optional<std::size_t> bytes = lorica::checked_add(source_bytes, kJsonTextSlackBytes);
	if (!bytes) return JsonLimit::budget;
	return charge(*bytes, 0, 1);
}

std::optional<JsonLimit> JsonParseMeter::admit_slots(std::size_t capacity, std::size_t slot_bytes) noexcept {
	if (!budget_) return std::nullopt;
	const std::optional<std::size_t> bytes = lorica::checked_multiply(capacity, slot_bytes);
	if (!bytes) return JsonLimit::budget;
	return charge(*bytes, 0, 1);
}

std::optional<JsonLimit> JsonParseMeter::admit_index() noexcept {
	return charge(kJsonIndexNodeBytes, 0, 1);
}

std::optional<JsonLimit> JsonParseMeter::admit_key() noexcept {
	return charge(kJsonIndexNodeBytes, 0, 1);
}

std::optional<JsonLimit> JsonParseMeter::charge(std::size_t bytes, std::size_t elements, std::size_t allocations) noexcept {
	if (!budget_) return std::nullopt;
	if (budget_->consume(bytes, elements, allocations)) return std::nullopt;
	return JsonLimit::budget;
}

}
