// Domain: foundation-runtime
//FollowFile のうち POSIX の側 (Windows は follow_file_win.cpp)
#include "follow_file.hpp"

#include <algorithm>
#include <cerrno>
#include <limits>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace portus::detail {
namespace {

[[noreturn]] void fail(const char* operation) {
	throw std::system_error(errno, std::generic_category(), operation);
}

int open_file(const std::filesystem::path& path) {
	const auto& validated = validate_follow_path(path);
	int fd = -1;
	do {
		// Opening a FIFO must not wait for a writer before we can reject it.
		fd = ::open(validated.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	} while (fd < 0 && errno == EINTR);
	if (fd < 0) fail("open");
	return fd;
}

struct stat file_stat(int fd) {
	struct stat info{};
	int result = -1;
	do {
		result = fstat(fd, &info);
	} while (result < 0 && errno == EINTR);
	if (result < 0) fail("fstat");
	return info;
}

}

FollowFile::FollowFile(const std::filesystem::path& path) : fd_(open_file(path)) {}
FollowFile::~FollowFile() { ::close(fd_); }

FileFollowSnapshot FollowFile::snapshot() const {
	const auto info = file_stat(fd_);
	if (!S_ISREG(info.st_mode)) reject_non_regular_file();
	FileFollowId id{static_cast<std::uint64_t>(info.st_dev), {}};
	std::uint64_t inode = static_cast<std::uint64_t>(info.st_ino);
	for (std::size_t index = 0; index < sizeof(inode); ++index) {
		id.file[index] = static_cast<unsigned char>(inode & 0xff);
		inode >>= 8;
	}
	return {id, static_cast<std::uint64_t>(info.st_size)};
}

std::uint64_t FollowFile::size() const {
	return static_cast<std::uint64_t>(file_stat(fd_).st_size);
}

std::size_t FollowFile::read_at(std::uint64_t offset, std::span<char> destination) const {
	const auto length = std::min(destination.size(), static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
	ssize_t count = -1;
	do {
		count = pread(fd_, destination.data(), length, static_cast<off_t>(offset));
	} while (count < 0 && errno == EINTR);
	if (count < 0) fail("pread");
	return static_cast<std::size_t>(count);
}

}
