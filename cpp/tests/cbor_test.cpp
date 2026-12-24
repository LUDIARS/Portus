// Domain: service-chain
#include "portus/cbor.hpp"

#include <limits>
#include <string>

#include "test.hpp"

using portus::CborFailure;
using portus::CborLimits;
using portus::Json;
using portus::cbor_decode;
using portus::cbor_encode;

static std::string bytes(std::initializer_list<int> values) {
	std::string out;
	for (const int value : values) out.push_back(static_cast<char>(value));
	return out;
}

static CborFailure decode_failure(const std::string& input, const CborLimits& limits = {}) {
	const auto decoded = cbor_decode(input, limits);
	CHECK_EQ(decoded.value.has_value(), decoded.failure == CborFailure::none);
	return decoded.failure;
}

TEST(cbor_example_round_trip, "cbor: 仕様の例の params を同じバイト列で読み書きする") {
	const std::string wire = bytes({ 0xa1, 0x69 }) + "projectId" + bytes({ 0x64 }) + "demo";
	const auto decoded = cbor_decode(wire);
	CHECK(decoded.value.has_value());
	CHECK_EQ(decoded.value->at("projectId").as_string(), "demo");
	CHECK_EQ(cbor_encode(*decoded.value).bytes.value(), wire);
}

TEST(cbor_integers, "cbor: 整数は最短の形で書き、2^53 - 1 までを正確に読む") {
	const struct {
		double value;
		std::string wire;
	} cases[] = {
		{ 0, bytes({ 0x00 }) },
		{ 23, bytes({ 0x17 }) },
		{ 24, bytes({ 0x18, 0x18 }) },
		{ 255, bytes({ 0x18, 0xff }) },
		{ 256, bytes({ 0x19, 0x01, 0x00 }) },
		{ 65536, bytes({ 0x1a, 0x00, 0x01, 0x00, 0x00 }) },
		{ 4294967296.0, bytes({ 0x1b, 0, 0, 0, 1, 0, 0, 0, 0 }) },
		{ 9007199254740991.0, bytes({ 0x1b, 0x00, 0x1f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }) },
		{ -1, bytes({ 0x20 }) },
		{ -25, bytes({ 0x38, 0x18 }) },
		{ -9007199254740991.0, bytes({ 0x3b, 0x00, 0x1f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe }) },
	};
	for (const auto& item : cases) {
		CHECK_EQ(cbor_encode(Json(item.value)).bytes.value_or(""), item.wire);
		const auto decoded = cbor_decode(item.wire);
		CHECK(decoded.value && decoded.value->as_number() == item.value);
	}
	CHECK_EQ(decode_failure(bytes({ 0x1b, 0x00, 0x20, 0, 0, 0, 0, 0, 0 })), CborFailure::integer_range);
	CHECK_EQ(decode_failure(bytes({ 0x3b, 0x00, 0x1f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff })), CborFailure::integer_range);
}

TEST(cbor_rejects_forbidden_forms, "cbor: 使わない型と形を拒否する") {
	CHECK_EQ(decode_failure(""), CborFailure::truncated);
	CHECK_EQ(decode_failure(bytes({ 0xa0, 0x00 })), CborFailure::trailing_bytes);
	CHECK_EQ(decode_failure(bytes({ 0x18, 0x17 })), CborFailure::not_shortest);
	CHECK_EQ(decode_failure(bytes({ 0x78, 0x01, 0x61 })), CborFailure::not_shortest);
	CHECK_EQ(decode_failure(bytes({ 0xbf, 0xff })), CborFailure::not_shortest);
	CHECK_EQ(decode_failure(bytes({ 0xf9, 0x3c, 0x00 })), CborFailure::unsupported_type);
	CHECK_EQ(decode_failure(bytes({ 0x41, 0x61 })), CborFailure::unsupported_type);
	CHECK_EQ(decode_failure(bytes({ 0xc0, 0x00 })), CborFailure::unsupported_type);
	CHECK_EQ(decode_failure(bytes({ 0xf7 })), CborFailure::unsupported_type);
	CHECK_EQ(decode_failure(bytes({ 0x61, 0xff })), CborFailure::invalid_text);
	CHECK_EQ(decode_failure(bytes({ 0xa1, 0x01, 0x02 })), CborFailure::invalid_key);
	CHECK_EQ(decode_failure(bytes({ 0xa2, 0x61, 0x61, 0x01, 0x61, 0x61, 0x02 })), CborFailure::duplicate_key);
}

TEST(cbor_limits, "cbor: 深さ・数・長さの上限は、確保する前に効く") {
	CHECK_EQ(decode_failure(std::string(16, '\x81') + '\0'), CborFailure::none);
	CHECK_EQ(decode_failure(std::string(17, '\x81') + '\0'), CborFailure::too_deep);
	//中身の無い巨大な長さ
	CHECK_EQ(decode_failure(bytes({ 0x9a, 0xff, 0xff, 0xff, 0xff })), CborFailure::too_many_items);
	CHECK_EQ(decode_failure(bytes({ 0x99, 0x0f, 0xff })), CborFailure::truncated);
	CHECK_EQ(decode_failure(bytes({ 0x7b, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff })), CborFailure::truncated);
	CborLimits limits;
	limits.max_items = 3;
	CHECK_EQ(decode_failure(bytes({ 0x82, 0x01, 0x02 }), limits), CborFailure::none);
	CHECK_EQ(decode_failure(bytes({ 0xa2, 0x61, 0x61, 0x01, 0x61, 0x62, 0x02 }), limits), CborFailure::too_many_items);
	limits.max_bytes = 2;
	CHECK_EQ(decode_failure(bytes({ 0x82, 0x01, 0x02 }), limits), CborFailure::too_large);
	CHECK_EQ(cbor_encode(Json("abc"), limits).failure, CborFailure::too_large);
}

TEST(cbor_many_keys, "cbor: 多数のキーの重複の検査が 2 乗時間にならない") {
	Json::Object members;
	for (int i = 0; i < 30000; ++i) members.emplace_back("k" + std::to_string(i), Json(i));
	const auto encoded = cbor_encode(Json::from_members(std::move(members)));
	CHECK(encoded.bytes.has_value());
	const auto start = std::chrono::steady_clock::now();
	CHECK_EQ(decode_failure(*encoded.bytes), CborFailure::none);
	CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(1000) * testing::kTimeScale);
}

TEST(cbor_encode_is_deterministic, "cbor: キーを書いた順によらず同じバイト列になり、書けない値を拒否する") {
	const Json a = Json::object({ { "bb", 1 }, { "a", Json::array({ true, nullptr }) }, { "c", -1 } });
	const Json b = Json::object({ { "c", -1 }, { "a", Json::array({ true, nullptr }) }, { "bb", 1 } });
	CHECK_EQ(cbor_encode(a).bytes.value(), cbor_encode(b).bytes.value());
	CHECK_EQ(cbor_encode(a).bytes.value(), bytes({ 0xa3, 0x61, 0x61, 0x82, 0xf5, 0xf6, 0x61, 0x63, 0x20, 0x62, 0x62, 0x62, 0x01 }));
	CHECK_EQ(cbor_encode(Json(1.5)).failure, CborFailure::integer_range);
	CHECK_EQ(cbor_encode(Json(std::numeric_limits<double>::quiet_NaN())).failure, CborFailure::integer_range);
	CHECK_EQ(cbor_encode(Json(9007199254740992.0)).failure, CborFailure::integer_range);
	CHECK_EQ(cbor_encode(Json(std::string("\xff"))).failure, CborFailure::invalid_text);
	CHECK_EQ(cbor_encode(Json::from_members({ { "a", 1 }, { "a", 2 } })).failure, CborFailure::duplicate_key);
}
