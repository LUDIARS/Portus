// Domain: service-chain
#pragma once
//サービス間通信の本文に使う CBOR (RFC 8949) の一部だけを、厳しく読み書きする
//  型は整数・text string・配列・map・true / false / null。浮動小数点数・byte string・tag・undefined は読みも書きもしない
//  長さは確定した形、整数と長さは最短の形、map のキーは重複しない text string、末尾に余りを残さない
//  仕様: AIFormat protocol/service-transport.md「CBOR の規則」。整数は Json が正確に持てる ±(2^53 - 1) まで
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "portus/json.hpp"

namespace portus {

struct CborLimits {
	std::size_t max_bytes = 1024 * 1024;
	std::size_t max_items = 65536;	//値とキーの合計
	std::size_t max_depth = 16;		//根を 0 とする入れ子
};

enum class CborFailure {
	none,
	too_large,			//max_bytes を超える
	too_many_items,		//max_items を超える
	too_deep,			//max_depth を超える
	truncated,			//途中で終わっている
	trailing_bytes,		//値の後ろに余りがある
	not_shortest,		//整数か長さが最短の形でない、不定長、予約された長さ
	unsupported_type,	//使わない型
	integer_range,		//±(2^53 - 1) の外、または整数でない数
	invalid_text,		//UTF-8 として不正
	invalid_key,		//キーが text string でない
	duplicate_key,
};
const char* to_string(CborFailure failure);

struct CborDecoded {
	std::optional<Json> value;	//失敗なら空
	CborFailure failure = CborFailure::none;
};

struct CborEncoded {
	std::optional<std::string> bytes;	//失敗なら空
	CborFailure failure = CborFailure::none;
};

//失敗は failure で返し、例外を出さない (メモリの確保に失敗したときだけは、続けられないので終了する)
CborDecoded cbor_decode(std::string_view bytes, const CborLimits& limits = {}) noexcept;

//map のキーは、符号化したキーのバイト順 (RFC 8949 §4.2.1) に並べる。同じ値はいつも同じバイト列になる
CborEncoded cbor_encode(const Json& value, const CborLimits& limits = {});

}
