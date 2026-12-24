// Domain: web-source
#include "portus/web/text/text.hpp"

namespace portus::web::js {

std::string slice_units(std::string_view text, std::size_t units) {
	std::size_t used = 0;
	std::size_t at = 0;
	while (at < text.size()) {
		const auto lead = static_cast<unsigned char>(text[at]);
		const std::size_t bytes = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
		used += bytes == 4 ? 2 : 1;
		if (used > units) break;
		at += bytes;
	}
	return std::string(text.substr(0, at));
}

std::string last_units(std::string_view text, std::size_t units) {
	std::size_t used = 0;
	std::size_t at = text.size();
	while (at > 0) {
		std::size_t start = at - 1;
		while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) --start;
		used += at - start == 4 ? 2 : 1;
		if (used > units) break;
		at = start;
	}
	return std::string(text.substr(at));
}

}
