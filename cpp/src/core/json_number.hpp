// Domain: foundation-runtime
#pragma once
//JSON の数値の表記と double の変換。書き出しは JSON.stringify と同じ (ECMA-262 の Number::toString)、読み取りは JSON.parse と同じ
#include <optional>
#include <string>
#include <string_view>

namespace portus::detail {

//value の表記を out の末尾に足す。最短の往復表記の数字列を ECMAScript の規則で並べる
//  1e21 以上と 1e-6 未満は指数形 (1e+21、1.5e-7)、それ以外は指数を使わない。-0 は "0"、NaN・±Infinity は "null"
void append_js_number(double value, std::string& out);

//JSON の文法どおりの数値の字句 (-?int frac? exp?) を、最も近い double にする (json_number_read.cpp)
//  ロケールに依らない。絶対値が大きすぎれば ±Infinity、小さすぎれば ±0 (JSON.parse と同じ)。字句の全体を読めなければ nullopt
std::optional<double> read_json_number(std::string_view literal);

}
