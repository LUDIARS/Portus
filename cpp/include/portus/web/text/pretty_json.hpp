// Domain: web-source
#pragma once
#include <string>

#include "portus/json.hpp"

namespace portus::web::js {

//JSON.stringify(value, null, 2)
[[nodiscard]] std::string pretty_json(const portus::Json& value);

}
