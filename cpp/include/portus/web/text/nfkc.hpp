// Domain: web-source
#pragma once
#include <string>
#include <string_view>

namespace portus::web::js {

//text.normalize('NFKC')。全角の英数字・半角のカナ・組文字などをそろえ、文字と濁点などを 1 文字にする
[[nodiscard]] std::string nfkc(std::string_view text);

}
