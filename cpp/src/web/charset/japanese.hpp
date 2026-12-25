// Domain: web-source
#pragma once
//日本語の文字コードを UTF-8 にする
#include <string>
#include <string_view>

namespace portus::web::charset {

[[nodiscard]] std::string decode_shift_jis(std::string_view bytes);
[[nodiscard]] std::string decode_euc_jp(std::string_view bytes);
[[nodiscard]] std::string decode_iso2022_jp(std::string_view bytes);

}
