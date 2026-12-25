// Domain: web-source
#pragma once
#include <string>

namespace portus::web::js {

//整数の value.toLocaleString('ja-JP')。3 桁ごとに , を入れる
[[nodiscard]] std::string grouped_number(double value);

}
