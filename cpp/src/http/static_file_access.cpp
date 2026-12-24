// Domain: http-server
#include "static_file_access.hpp"

#include <fstream>
#include <stdexcept>
#include <system_error>

#include <lorica/checked_size.hpp>

#include "static_file_os.hpp"

namespace portus::detail {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kReadChunkBytes = 64 * 1024;

StaticFileProblem walk(const fs::path& root, const std::vector<std::string>& segments, std::size_t max_bytes,
	std::uintmax_t& size, fs::path& full) {
	full = root;
	for (std::size_t i = 0; i < segments.size(); ++i) {
		full /= segments[i];
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(full, ec);
		if (ec || !fs::exists(status)) return StaticFileProblem::missing;
		if (is_static_link(full, status)) return StaticFileProblem::link;
		const bool is_last = i + 1 == segments.size();
		if (!is_last && !fs::is_directory(status)) return StaticFileProblem::missing;
		if (is_last && !fs::is_regular_file(status)) return StaticFileProblem::not_regular;
	}
	std::error_code ec;
	size = fs::file_size(full, ec);
	if (ec) return StaticFileProblem::missing;
	if (size > max_bytes) return StaticFileProblem::too_large;
	return StaticFileProblem::none;
}

}

StaticFileProblem inspect_static_file(const fs::path& root, const std::vector<std::string>& segments,
	std::size_t max_bytes, std::uintmax_t& size) {
	fs::path full;
	return walk(root, segments, max_bytes, size, full);
}

std::optional<StaticFileContent> read_static_file(const fs::path& root, const std::vector<std::string>& segments,
	std::size_t max_bytes) {
	std::uintmax_t size = 0;
	fs::path full;
	if (walk(root, segments, max_bytes, size, full) != StaticFileProblem::none) return std::nullopt;
	StaticFileContent content;
	if (!static_modified_epoch_ms(full, content.modified_ms)) return std::nullopt;

	std::ifstream in(full, std::ios::binary);
	if (!in) return std::nullopt;
	content.bytes.reserve(static_cast<std::size_t>(size));
	std::string chunk(kReadChunkBytes, '\0');
	for (;;) {
		in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
		const std::streamsize got = in.gcount();
		if (got > 0) {
			//検査の後に伸びたファイルも上限で止める
			const auto total = lorica::checked_add(content.bytes.size(), static_cast<std::size_t>(got));
			if (!total || *total > max_bytes) return std::nullopt;
			content.bytes.append(chunk.data(), static_cast<std::size_t>(got));
		}
		if (!in) break;
	}
	if (in.bad()) return std::nullopt;
	return content;
}

fs::path canonical_static_root(const fs::path& root) {
	std::error_code ec;
	const fs::path canonical = fs::canonical(root, ec);
	if (ec || !fs::is_directory(canonical, ec) || ec) throw std::invalid_argument("static root is not a directory");
	return canonical;
}

const char* describe_static_problem(StaticFileProblem problem) {
	switch (problem) {
	case StaticFileProblem::none: return "ok";
	case StaticFileProblem::missing: return "not found";
	case StaticFileProblem::link: return "is a symbolic link or reparse point";
	case StaticFileProblem::not_regular: return "is not a regular file";
	case StaticFileProblem::too_large: return "exceeds max_file_bytes";
	}
	return "unknown";
}

}
