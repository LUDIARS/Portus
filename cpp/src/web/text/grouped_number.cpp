// Domain: web-source
#include "portus/web/text/grouped_number.hpp"

#include <cmath>
#include <cstddef>

#include "portus/json.hpp"

#include "portus/web/text/coerce.hpp"

namespace portus::web::js {

std::string grouped_number(double value) {
	std::string digits = to_string(portus::Json(std::fabs(value)));
	for (std::size_t at = digits.size(); at > 3; at -= 3) digits.insert(at - 3, 1, ',');
	return (value < 0 ? "-" : "") + digits;
}

}
