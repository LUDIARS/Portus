// Domain: web-source
#include "portus/web/text/coerce.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>

#include "portus/text.hpp"

namespace portus::web::js {

using portus::Json;

std::string to_string(const Json& value) {
	if (value.is_string()) return value.as_string();
	if (value.is_number()) {
		const double number = value.as_number();
		if (std::isnan(number)) return "NaN";
		if (std::isinf(number)) return number > 0 ? "Infinity" : "-Infinity";
		return value.dump();
	}
	if (value.is_array()) {
		//Array.prototype.join。null は空文字列になる
		std::string out;
		bool first = true;
		for (const Json& item : value.items()) {
			if (!first) out += ',';
			if (!item.is_null()) out += to_string(item);
			first = false;
		}
		return out;
	}
	if (value.is_object()) return "[object Object]";
	return value.dump();	//null / true / false
}

double to_number(const Json& value) {
	if (value.is_number()) return value.as_number();
	if (value.is_null()) return 0;
	if (value.is_bool()) return value.as_bool() ? 1 : 0;
	return portus::js_number(to_string(value)).value_or(std::numeric_limits<double>::quiet_NaN());
}

double to_number(const Json* field) {
	return field ? to_number(*field) : std::numeric_limits<double>::quiet_NaN();
}

bool truthy(const Json& value) {
	if (value.is_null()) return false;
	if (value.is_bool()) return value.as_bool();
	if (value.is_number()) return value.as_number() != 0 && !std::isnan(value.as_number());
	if (value.is_string()) return !value.as_string().empty();
	return true;
}

std::string trimmed(const Json& value) {
	return value.is_null() ? "" : std::string(portus::ecma_trim(to_string(value)));
}

const Json& property(const Json& value, std::string_view key) {
	if (value.is_null()) throw std::runtime_error("Cannot read properties of null (reading '" + std::string(key) + "')");
	return value.at(key);
}

std::optional<std::string> string_only(const Json& value) {
	if (!value.is_string()) return std::nullopt;
	return value.as_string();
}

}
