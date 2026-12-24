// Domain: service-chain
#include "portus/cbor.hpp"

#include <algorithm>
#include <span>

#include <lorica/byte_reader.hpp>
#include <lorica/checked_integer.hpp>
#include <lorica/input_budget.hpp>

#include "cbor_head.hpp"
#include "portus/util.hpp"

namespace portus {

namespace {

using namespace cbor_detail;

struct Head {
	unsigned major;
	std::uint64_t value;
};

class Reader {
public:
	Reader(std::string_view bytes, const CborLimits& limits)
		: text_(bytes)
		, bytes_(std::as_bytes(std::span<const char>(bytes.data(), bytes.size())))
		, budget_(lorica::budget_limits{ bytes.size(), limits.max_items, limits.max_items, limits.max_depth }) {}

	std::optional<Json> read_all() {
		auto value = read_value(0);
		if (value && bytes_.remaining() != 0) return fail(CborFailure::trailing_bytes);
		return value;
	}
	CborFailure failure() const { return failure_; }

private:
	std::nullopt_t fail(CborFailure failure) {
		failure_ = failure;
		return std::nullopt;
	}

	template <class T>
	std::optional<std::uint64_t> read_argument(std::uint64_t least) {
		const auto value = bytes_.read_big_endian<T>();
		if (!value) return fail(CborFailure::truncated);
		if (*value < least) return fail(CborFailure::not_shortest);
		return *value;
	}

	std::optional<Head> read_head() {
		const auto first = bytes_.read_big_endian<std::uint8_t>();
		if (!first) return fail(CborFailure::truncated);
		const unsigned major = *first >> 5;
		const unsigned info = *first & 0x1Fu;
		if (info < 24) return Head{ major, info };
		//種別 7 の 24 以上は浮動小数点数か拡張の単純値
		if (major == kSimple) return fail(CborFailure::unsupported_type);
		std::optional<std::uint64_t> value;
		switch (info) {
		case 24: value = read_argument<std::uint8_t>(24); break;
		case 25: value = read_argument<std::uint16_t>(0x100); break;
		case 26: value = read_argument<std::uint32_t>(0x10000); break;
		case 27: value = read_argument<std::uint64_t>(0x100000000); break;
		default: return fail(CborFailure::not_shortest);
		}
		if (!value) return std::nullopt;
		return Head{ major, *value };
	}

	std::optional<std::string> read_text(std::uint64_t length) {
		const auto size = lorica::narrow<std::size_t>(length);
		if (!size || *size > bytes_.remaining()) return fail(CborFailure::truncated);
		const std::string_view text = text_.substr(bytes_.offset(), *size);
		if (!bytes_.skip(*size)) return fail(CborFailure::truncated);
		if (!utf8_valid(text)) return fail(CborFailure::invalid_text);
		return std::string(text);
	}

	//中身は 1 つにつき 1 バイト以上あるので、残りより多い数は読み始めずに断る (確保の量を入力の長さで抑える)
	std::optional<std::size_t> read_count(std::uint64_t count) {
		if (count > budget_.remaining().elements) return fail(CborFailure::too_many_items);
		const auto size = lorica::narrow<std::size_t>(count);
		if (!size || *size > bytes_.remaining()) return fail(CborFailure::truncated);
		return size;
	}

	std::optional<Json> read_integer(const Head& head) {
		//負の数は -1 - value なので、value は 1 小さい所まで
		const std::uint64_t most = head.major == kNegative ? kMaxInteger - 1 : kMaxInteger;
		if (head.value > most) return fail(CborFailure::integer_range);
		const auto magnitude = static_cast<std::int64_t>(head.value);
		return Json(head.major == kNegative ? -1 - magnitude : magnitude);
	}

	std::optional<Json> read_array(std::uint64_t length, std::size_t depth) {
		const auto count = read_count(length);
		if (!count) return std::nullopt;
		Json::Array items;
		items.reserve(*count);
		for (std::size_t i = 0; i < *count; ++i) {
			auto item = read_value(depth + 1);
			if (!item) return std::nullopt;
			items.push_back(std::move(*item));
		}
		return Json(std::move(items));
	}

	std::optional<std::string> read_key() {
		if (!budget_.consume(0, 1, 1)) return fail(CborFailure::too_many_items);
		const auto head = read_head();
		if (!head) return std::nullopt;
		if (head->major != kText) return fail(CborFailure::invalid_key);
		return read_text(head->value);
	}

	std::optional<Json> read_map(std::uint64_t length, std::size_t depth) {
		const auto count = read_count(length);
		if (!count) return std::nullopt;
		Json::Object members;
		members.reserve(*count);
		for (std::size_t i = 0; i < *count; ++i) {
			auto key = read_key();
			if (!key) return std::nullopt;
			auto item = read_value(depth + 1);
			if (!item) return std::nullopt;
			members.emplace_back(std::move(*key), std::move(*item));
		}
		if (has_duplicate_key(members)) return fail(CborFailure::duplicate_key);
		return Json::from_members(std::move(members));
	}

	//相手が選んだキーで 2 乗時間にならないよう、並べてから隣どうしを比べる
	static bool has_duplicate_key(const Json::Object& members) {
		std::vector<std::string_view> keys;
		keys.reserve(members.size());
		for (const auto& member : members) keys.push_back(member.first);
		std::sort(keys.begin(), keys.end());
		return std::adjacent_find(keys.begin(), keys.end()) != keys.end();
	}

	std::optional<Json> read_simple(std::uint64_t value) {
		switch (value) {
		case kFalse: return Json(false);
		case kTrue: return Json(true);
		case kNull: return Json(nullptr);
		default: return fail(CborFailure::unsupported_type);
		}
	}

	std::optional<Json> read_value(std::size_t depth) {
		if (!budget_.permits_depth(depth)) return fail(CborFailure::too_deep);
		if (!budget_.consume(0, 1, 1)) return fail(CborFailure::too_many_items);
		const auto head = read_head();
		if (!head) return std::nullopt;
		switch (head->major) {
		case kUnsigned:
		case kNegative: return read_integer(*head);
		case kText: {
			auto text = read_text(head->value);
			if (!text) return std::nullopt;
			return Json(std::move(*text));
		}
		case kArray: return read_array(head->value, depth);
		case kMap: return read_map(head->value, depth);
		case kSimple: return read_simple(head->value);
		default: return fail(CborFailure::unsupported_type);
		}
	}

	std::string_view text_;
	lorica::byte_reader bytes_;
	lorica::input_budget budget_;
	CborFailure failure_ = CborFailure::none;
};

}

CborDecoded cbor_decode(std::string_view bytes, const CborLimits& limits) noexcept {
	if (bytes.size() > limits.max_bytes) return { std::nullopt, CborFailure::too_large };
	Reader reader(bytes, limits);
	auto value = reader.read_all();
	return { std::move(value), reader.failure() };
}

}
