// Domain: http-server
#include "static_range.hpp"

#include <algorithm>
#include <limits>

#include <lorica/checked_size.hpp>

#include "portus/util.hpp"

namespace portus::detail {

namespace {

enum class RangeKind { suffix, open_ended, bounded };

struct RangeSpec {
	RangeKind kind;
	std::size_t start;	//suffix では末尾からの長さ
	std::size_t end;
};

bool all_digits(std::string_view s) {
	for (const char c : s) {
		if (c < '0' || c > '9') return false;
	}
	return true;
}

//JS の Number(数字列)。size_t に収まらない値は最大値に飽和させる (比べた結果は Number と同じになる)
std::size_t saturating_number(std::string_view digits) {
	constexpr std::size_t kMax = std::numeric_limits<std::size_t>::max();
	std::size_t value = 0;
	for (const char c : digits) {
		const auto times_ten = lorica::checked_multiply(value, std::size_t{10});
		const auto next = times_ten ? lorica::checked_add(*times_ten, static_cast<std::size_t>(c - '0')) : std::nullopt;
		if (!next) return kMax;
		value = *next;
	}
	return value;
}

//@hono/node-server の parseByteRange。合わないときは "0-" (open-ended 0)
RangeSpec parse_range(std::string_view header) {
	const std::string_view spec = starts_with(header, "bytes=") ? header.substr(6) : header;
	const std::size_t dash = spec.find('-');
	const bool matches = spec != "-" && dash != std::string_view::npos
		&& all_digits(spec.substr(0, dash)) && all_digits(spec.substr(dash + 1));
	if (!matches) return { RangeKind::open_ended, 0, 0 };
	const std::string_view start = spec.substr(0, dash);
	const std::string_view end = spec.substr(dash + 1);
	if (start.empty()) return { RangeKind::suffix, saturating_number(end), 0 };
	if (end.empty()) return { RangeKind::open_ended, saturating_number(start), 0 };
	return { RangeKind::bounded, saturating_number(start), saturating_number(end) };
}

}

std::optional<ByteRange> resolve_byte_range(std::string_view header, std::size_t size) {
	if (size == 0) return std::nullopt;
	const RangeSpec spec = parse_range(header);
	if (spec.kind == RangeKind::suffix) {
		if (spec.start == 0) return std::nullopt;
		return ByteRange{ spec.start >= size ? 0 : size - spec.start, size - 1 };
	}
	const std::size_t last = spec.kind == RangeKind::bounded ? std::min(spec.end, size - 1) : size - 1;
	if (spec.start >= size || spec.start > last) return std::nullopt;
	return ByteRange{ spec.start, last };
}

}
