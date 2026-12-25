// Domain: web-source
#pragma once
//文字列から整数への変換 (RULE_CODE_CPP §C2.2)。JavaScript の数の読み方が要る所は coerce.hpp と parse_float.hpp を使う
#include <charconv>
#include <concepts>
#include <optional>
#include <string_view>
#include <system_error>

namespace portus::web::js {

//文字列の全部が 1 つの 10 進の整数のときだけ値を返す。空・余りの文字 (前後の空白、"+")・T に収まらない値は nullopt
template <std::integral T>
[[nodiscard]] std::optional<T> parse_ascii_integer(std::string_view text) {
	T value{};
	const char* const end = text.data() + text.size();
	const auto [stopped, error] = std::from_chars(text.data(), end, value);
	if (error != std::errc{} || stopped != end) return std::nullopt;
	return value;
}

}
