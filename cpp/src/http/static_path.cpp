// Domain: http-server
#include "static_path.hpp"

namespace portus::detail {

namespace {

bool is_segment_char(char c) {
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

bool is_valid_segment(std::string_view segment) {
	if (segment.empty() || segment.front() == '.' || segment.back() == '.') return false;
	for (const char c : segment) {
		if (!is_segment_char(c)) return false;
	}
	return true;
}

}

std::optional<std::vector<std::string>> split_static_path(std::string_view path) {
	std::vector<std::string> segments;
	std::size_t start = 0;
	for (;;) {
		const std::size_t slash = path.find('/', start);
		const std::string_view segment = path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
		if (!is_valid_segment(segment)) return std::nullopt;
		segments.emplace_back(segment);
		if (slash == std::string_view::npos) return segments;
		start = slash + 1;
	}
}

}
