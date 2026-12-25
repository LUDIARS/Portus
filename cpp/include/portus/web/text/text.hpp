// Domain: web-source
#pragma once
//UTF-8 の文字列を、JavaScript と同じ数え方 (UTF-16 の単位) で扱う
#include <cstddef>
#include <string>
#include <string_view>

namespace portus::web::js {

//text.slice(0, units)。4 バイトの文字の途中に当たるときは、その文字ごと落とす (JS は片割れを残す)
[[nodiscard]] std::string slice_units(std::string_view text, std::size_t units);
//text.slice(-units)。4 バイトの文字の途中に当たるときは、その文字ごと落とす
[[nodiscard]] std::string last_units(std::string_view text, std::size_t units);

}
