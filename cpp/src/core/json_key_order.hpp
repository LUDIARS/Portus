// Domain: foundation-runtime
#pragma once
//JSON.stringify が使うオブジェクトのキーの順 (ECMA-262 OrdinaryOwnPropertyKeys)
//  配列添字の形のキーを数値の昇順に先に、残りを書いた順に並べる
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "portus/json.hpp"

namespace portus::detail {

//key が配列添字 ("0"〜"4294967294" の正規の 10 進表記。先頭 0・符号・空白なし) ならその値
std::optional<std::uint32_t> array_index_key(std::string_view key);

//members に配列添字の形のキーがあるか。無ければ書いた順のまま出せる
bool has_array_index_key(const Json::Object& members);

//JSON.stringify の順に並べた members の添字
std::vector<std::size_t> js_key_order(const Json::Object& members);

}
