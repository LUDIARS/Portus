// Domain: foundation-runtime
//FollowFile のうち Windows の側 (POSIX は follow_file_posix.cpp)
#include "follow_file.hpp"

#include <algorithm>
#include <system_error>

namespace portus::detail {
namespace {

[[noreturn]] void fail(const char* operation, DWORD error = GetLastError()) {
	throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

HANDLE open_file(const std::filesystem::path& path) {
	const HANDLE handle = CreateFileW(validate_follow_path(path).c_str(), GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle == INVALID_HANDLE_VALUE) fail("CreateFileW");
	return handle;
}

}

FollowFile::FollowFile(const std::filesystem::path& path) : handle_(open_file(path)) {}
FollowFile::~FollowFile() { CloseHandle(handle_); }

FileFollowSnapshot FollowFile::snapshot() const {
	if (GetFileType(handle_) != FILE_TYPE_DISK) reject_non_regular_file();
	FILE_ID_INFO info{};
	if (!GetFileInformationByHandleEx(handle_, FileIdInfo, &info, sizeof(info))) {
		fail("GetFileInformationByHandleEx(FileIdInfo)");
	}
	FileFollowId id{info.VolumeSerialNumber, {}};
	std::copy_n(info.FileId.Identifier, id.file.size(), id.file.begin());
	return {id, size()};
}

std::uint64_t FollowFile::size() const {
	LARGE_INTEGER length{};
	if (!GetFileSizeEx(handle_, &length)) fail("GetFileSizeEx");
	return static_cast<std::uint64_t>(length.QuadPart);
}

std::size_t FollowFile::read_at(std::uint64_t offset, std::span<char> destination) const {
	const std::lock_guard lock(position_mutex_);
	LARGE_INTEGER position{};
	position.QuadPart = static_cast<LONGLONG>(offset);
	if (!SetFilePointerEx(handle_, position, nullptr, FILE_BEGIN)) fail("SetFilePointerEx");
	const auto length = static_cast<DWORD>(std::min<std::size_t>(destination.size(), MAXDWORD));
	DWORD count = 0;
	if (!ReadFile(handle_, destination.data(), length, &count, nullptr)) {
		const auto error = GetLastError();
		if (error == ERROR_HANDLE_EOF) return 0;
		fail("ReadFile", error);
	}
	return count;
}

}
