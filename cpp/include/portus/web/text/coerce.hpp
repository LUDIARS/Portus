// Domain: web-source
#pragma once
//要求の本文 (JSON) を、JavaScript と同じ決まりで文字列や数にする。Node 版の経路が String(x) や Number(x) に頼っている所で使う
#include <optional>
#include <string>
#include <string_view>

#include "portus/json.hpp"

namespace portus::web::js {

//String(value)。配列は "," で繋ぎ、オブジェクトは "[object Object]"
[[nodiscard]] std::string to_string(const portus::Json& value);

//Number(value)。数にならなければ NaN
[[nodiscard]] double to_number(const portus::Json& value);
//Number(body.x)。項目が無い (undefined) なら NaN。to_number(body.find("x")) の形で使う
[[nodiscard]] double to_number(const portus::Json* field);

//if (value) と同じ
[[nodiscard]] bool truthy(const portus::Json& value);

//String(value ?? '').trim()
[[nodiscard]] std::string trimmed(const portus::Json& value);

//value.key。null の中を読もうとしたら、JavaScript の TypeError と同じ文で失敗する (LLM の返事の配列に null が混ざることがある)
[[nodiscard]] const portus::Json& property(const portus::Json& value, std::string_view key);

//typeof value === 'string' のときだけ、その文字列
[[nodiscard]] std::optional<std::string> string_only(const portus::Json& value);

}
