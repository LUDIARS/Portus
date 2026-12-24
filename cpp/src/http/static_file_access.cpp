// Domain: http-server
#include "static_file_access.hpp"

#include <chrono>
#include <fstream>
#include <stdexcept>
#include <system_error>

#include <lorica/checked_size.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace portus::detail {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kReadChunkBytes = 64 * 1024;

//Windows はシンボリックリンクに限らず、ジャンクションなどのリパースポイントを全部拒否する
bool is_link(const fs::path& path, const fs::file_status& status) {
#ifdef _WIN32
	const DWORD attributes = GetFileAttributesW(path.c_str());
	return fs::is_symlink(status) || attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
	(void)path;
	return fs::is_symlink(status);
#endif
}

//最終更新を UNIX エポック ms で読む。Node (libuv) と同じく、Windows は FILETIME を、POSIX は stat の時刻をそのまま換算する
bool modified_epoch_ms(const fs::path& path, std::int64_t& out) {
#ifdef _WIN32
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
	constexpr std::int64_t kTicksPerMs = 10000;						//FILETIME は 100ns 単位
	constexpr std::int64_t kUnixEpochTicks = 116444736000000000;	//1601-01-01 から 1970-01-01 まで
	const std::uint64_t ticks = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
	const std::int64_t since_unix = static_cast<std::int64_t>(ticks) - kUnixEpochTicks;
	const std::int64_t ms = since_unix / kTicksPerMs;
	out = (since_unix % kTicksPerMs != 0 && since_unix < 0) ? ms - 1 : ms;
	return true;
#else
	std::error_code ec;
	const fs::file_time_type time = fs::last_write_time(path, ec);
	if (ec) return false;
	const auto system_time = std::chrono::file_clock::to_sys(time);
	out = std::chrono::floor<std::chrono::milliseconds>(system_time.time_since_epoch()).count();
	return true;
#endif
}

StaticFileProblem walk(const fs::path& root, const std::vector<std::string>& segments, std::size_t max_bytes,
	std::uintmax_t& size, fs::path& full) {
	full = root;
	for (std::size_t i = 0; i < segments.size(); ++i) {
		full /= segments[i];
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(full, ec);
		if (ec || !fs::exists(status)) return StaticFileProblem::missing;
		if (is_link(full, status)) return StaticFileProblem::link;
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
	if (!modified_epoch_ms(full, content.modified_ms)) return std::nullopt;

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
