// Domain: service-chain
#include "portus/cbor.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <lorica/input_budget.hpp>

#include "cbor_head.hpp"
#include "portus/util.hpp"

namespace portus {

namespace {

using namespace cbor_detail;

class Writer {
public:
	explicit Writer(const CborLimits& limits)
		: budget_(lorica::budget_limits{ limits.max_bytes, limits.max_items, limits.max_items, limits.max_depth }) {}

	bool write_value(const Json& value, std::size_t depth) {
		if (!budget_.permits_depth(depth)) return fail(CborFailure::too_deep);
		if (!budget_.consume(0, 1, 0)) return fail(CborFailure::too_many_items);
		if (value.is_null()) return write_byte(kSimple << 5 | kNull);
		if (value.is_bool()) return write_byte(kSimple << 5 | (value.as_bool() ? kTrue : kFalse));
		if (value.is_number()) return write_number(value.as_number());
		if (value.is_string()) return write_text(value.as_string());
		if (value.is_array()) return write_array(value.items(), depth);
		return write_map(value.members(), depth);
	}

	std::string take() { return std::move(out_); }
	CborFailure failure() const { return failure_; }

private:
	bool fail(CborFailure failure) {
		failure_ = failure;
		return false;
	}

	bool write_byte(unsigned byte) {
		if (!budget_.consume(1, 0, 0)) return fail(CborFailure::too_large);
		out_.push_back(static_cast<char>(byte));
		return true;
	}

	bool write_head(unsigned major, std::uint64_t value) {
		const unsigned top = major << 5;
		if (value < 24) return write_byte(top | static_cast<unsigned>(value));
		if (value <= 0xFF) return write_byte(top | 24) && write_big_endian(value, 1);
		if (value <= 0xFFFF) return write_byte(top | 25) && write_big_endian(value, 2);
		if (value <= 0xFFFFFFFF) return write_byte(top | 26) && write_big_endian(value, 4);
		return write_byte(top | 27) && write_big_endian(value, 8);
	}

	bool write_big_endian(std::uint64_t value, int bytes) {
		for (int shift = (bytes - 1) * 8; shift >= 0; shift -= 8) {
			if (!write_byte(static_cast<unsigned>((value >> shift) & 0xFF))) return false;
		}
		return true;
	}

	bool write_number(double number) {
		constexpr auto kMost = static_cast<double>(kMaxInteger);
		//NaN はどの比較も偽になるので、範囲の中であることを確かめる形にする
		if (!(number >= -kMost && number <= kMost) || std::trunc(number) != number) return fail(CborFailure::integer_range);
		const auto integer = static_cast<std::int64_t>(number);
		if (integer >= 0) return write_head(kUnsigned, static_cast<std::uint64_t>(integer));
		return write_head(kNegative, static_cast<std::uint64_t>(-(integer + 1)));
	}

	bool write_text(std::string_view text) {
		if (!utf8_valid(text)) return fail(CborFailure::invalid_text);
		if (!write_head(kText, text.size())) return false;
		if (!budget_.consume(text.size(), 0, 0)) return fail(CborFailure::too_large);
		out_.append(text);
		return true;
	}

	bool write_array(const Json::Array& items, std::size_t depth) {
		if (!write_head(kArray, items.size())) return false;
		return std::all_of(items.begin(), items.end(), [&](const Json& item) { return write_value(item, depth + 1); });
	}

	bool write_map(const Json::Object& members, std::size_t depth) {
		//符号化したキーのバイト順は、短い順、同じ長さなら中身のバイト順と同じ (長さの頭が先に来るため)
		std::vector<const Json::Member*> sorted;
		sorted.reserve(members.size());
		for (const auto& member : members) sorted.push_back(&member);
		std::sort(sorted.begin(), sorted.end(), [](const Json::Member* a, const Json::Member* b) {
			if (a->first.size() != b->first.size()) return a->first.size() < b->first.size();
			return a->first < b->first;
		});
		if (!write_head(kMap, sorted.size())) return false;
		const std::string* previous = nullptr;
		for (const Json::Member* member : sorted) {
			if (previous && *previous == member->first) return fail(CborFailure::duplicate_key);
			previous = &member->first;
			if (!budget_.consume(0, 1, 0)) return fail(CborFailure::too_many_items);
			if (!write_text(member->first) || !write_value(member->second, depth + 1)) return false;
		}
		return true;
	}

	lorica::input_budget budget_;
	std::string out_;
	CborFailure failure_ = CborFailure::none;
};

}

CborEncoded cbor_encode(const Json& value, const CborLimits& limits) {
	Writer writer(limits);
	if (!writer.write_value(value, 0)) return { std::nullopt, writer.failure() };
	return { writer.take(), CborFailure::none };
}

}
