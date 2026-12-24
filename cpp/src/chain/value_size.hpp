// Domain: service-chain
#pragma once
//値が封筒の中で占める大きさ。封筒の CBOR が受け手の既定の上限 (CborLimits) に収まるように、入れる前に数える
#include <algorithm>
#include <cstddef>
#include <optional>

#include "portus/cbor.hpp"

namespace portus::chain_detail {

//封筒の中では、req.input がいちばん深い (封筒 → trace → 行 → req → input) ので 4 段下がる
inline constexpr std::size_t kValueMaxDepth = 12;
//行 1 つの result と req.input、data が、1 つの body に収まる
inline constexpr std::size_t kValuesPerBody = 4;
inline constexpr std::size_t kValueMaxItems = CborLimits{}.max_items / kValuesPerBody - 64;

//値とキーの合計。CborLimits::max_items と同じ数え方
inline std::size_t count_items(const Json& value) {
	std::size_t count = 1;
	for (const Json& item : value.items()) count += count_items(item);
	for (const auto& member : value.members()) count += 1 + count_items(member.second);
	return count;
}

//CBOR の大きさ。深さ・数・max_bytes のどれかを超えるか、CBOR にできなければ空
inline std::optional<std::size_t> value_bytes(const Json& value, std::size_t max_bytes) {
	CborLimits limits;
	limits.max_bytes = max_bytes;
	limits.max_items = kValueMaxItems;
	limits.max_depth = kValueMaxDepth;
	const auto encoded = cbor_encode(value, limits);
	if (!encoded.bytes) return std::nullopt;
	return encoded.bytes->size();
}

}
