// Domain: foundation-runtime
#pragma once

#include "portus/file_follow.hpp"

#include <span>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#include <windows.h>
#include <mutex>
#endif

namespace portus::detail {

// Shared by follow_file_win.cpp and follow_file_posix.cpp.
// Throws std::invalid_argument for an empty path or one with a NUL, otherwise returns the same reference.
const std::filesystem::path& validate_follow_path(const std::filesystem::path& path);
[[noreturn]] void reject_non_regular_file();

// Owns one platform file handle and translates metadata and positional reads.
// Thread-safety: thread-safe — reads take an explicit offset (POSIX pread; a mutex guards the file pointer on Windows).
class FollowFile {
public:
	// Acquire a native handle, which remains owned until destruction.
	explicit FollowFile(const std::filesystem::path& path);
	~FollowFile();
	FollowFile(const FollowFile&) = delete;
	FollowFile& operator=(const FollowFile&) = delete;

	// Query the native identity and current length on the same handle.
	[[nodiscard]] FileFollowSnapshot snapshot() const;
	// Refresh the length to detect truncation of the opened file.
	[[nodiscard]] std::uint64_t size() const;
	// Read at an offset bounded by the measured length into a nonempty buffer.
	[[nodiscard]] std::size_t read_at(std::uint64_t offset, std::span<char> destination) const;

private:
#ifdef _WIN32
	HANDLE handle_;
	mutable std::mutex position_mutex_;
#else
	int fd_;
#endif
};

}
