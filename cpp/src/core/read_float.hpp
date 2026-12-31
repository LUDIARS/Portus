// Domain: foundation-runtime
#pragma once
//double の字句の読み取り。浮動小数の std::from_chars を持たない標準ライブラリ (macOS の libc++) との違いをここに閉じ込める
#include <charconv>
#include <string_view>

namespace portus::detail {

//text の先頭から std::from_chars(first, last, value, format) と同じ約束で読む
//  (最も近い double に最近接偶数で丸める。範囲外は result_out_of_range。ロケールに依らない)
//  範囲外のときの value は使わないこと (MSVC の std::from_chars だけは無限大か 0 を書く)
//text は呼び出し側が字句の形を確かめたもの。数字・小数点・指数だけで、空白・先頭の '+'・"0x"・inf・nan を含まないこと
//format は general か hex
std::from_chars_result read_float(std::string_view text, double& value, std::chars_format format);

}
