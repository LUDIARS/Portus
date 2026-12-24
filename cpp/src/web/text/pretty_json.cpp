// Domain: web-source
#include "portus/web/text/pretty_json.hpp"

#include <cstddef>

namespace portus::web::js {

using portus::Json;

namespace {

void append_indented(std::string& out, const Json& value, std::size_t depth) {
	constexpr std::size_t kIndent = 2;
	const auto line = [&](std::size_t at) { out += "\n" + std::string(at * kIndent, ' '); };
	const std::size_t count = value.is_array() ? value.items().size() : value.members().size();
	if (count == 0) {
		out += value.dump();
		return;
	}
	out += value.is_array() ? '[' : '{';
	std::size_t written = 0;
	const auto next = [&] {
		if (written++ > 0) out += ',';
		line(depth + 1);
	};
	for (const Json& item : value.items()) {
		next();
		append_indented(out, item, depth + 1);
	}
	for (const auto& [key, item] : value.members()) {
		next();
		out += portus::json_quote(key) + ": ";
		append_indented(out, item, depth + 1);
	}
	line(depth);
	out += value.is_array() ? ']' : '}';
}

}

std::string pretty_json(const Json& value) {
	std::string out;
	append_indented(out, value, 0);
	return out;
}

}
