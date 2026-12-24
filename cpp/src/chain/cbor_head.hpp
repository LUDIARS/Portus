// Domain: service-chain
#pragma once
//CBOR の 1 バイト目に入る種別と、読み書きの両方で使う数の範囲
#include <cstdint>

namespace portus::cbor_detail {

enum Major : unsigned {
	kUnsigned = 0,
	kNegative = 1,
	kText = 3,
	kArray = 4,
	kMap = 5,
	kSimple = 7,
};

enum Simple : unsigned {
	kFalse = 20,
	kTrue = 21,
	kNull = 22,
};

inline constexpr std::uint64_t kMaxInteger = (std::uint64_t{ 1 } << 53) - 1;

}
