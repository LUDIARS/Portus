// Domain: web-source
#pragma once
//日本語や全角の英字も混ざる文字列の、大文字と小文字をそろえる (英字だけでよければ portus::to_lower)
#include <string>
#include <string_view>

namespace portus::web::js {

//text.toLowerCase()。ただし語の終わりの Σ も σ にする (JS は ς)
[[nodiscard]] std::string to_lower_case(std::string_view text);
//1 文字だけ。小文字が 2 文字になる İ は、そのまま返す
[[nodiscard]] char32_t to_lower_case(char32_t code_point);

}
