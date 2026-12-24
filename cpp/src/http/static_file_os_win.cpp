// Domain: http-server
#include "static_file_os.hpp"

#include <windows.h>

namespace portus::detail {

bool is_static_link(const std::filesystem::path& path, const std::filesystem::file_status& status) {
	const DWORD attributes = GetFileAttributesW(path.c_str());
	return std::filesystem::is_symlink(status) || attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool static_modified_epoch_ms(const std::filesystem::path& path, std::int64_t& out) {
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return false;
	constexpr std::int64_t kTicksPerMs = 10000;						//FILETIME は 100ns 単位
	constexpr std::int64_t kUnixEpochTicks = 116444736000000000;	//1601-01-01 から 1970-01-01 まで
	const std::uint64_t ticks = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
	const std::int64_t since_unix = static_cast<std::int64_t>(ticks) - kUnixEpochTicks;
	const std::int64_t ms = since_unix / kTicksPerMs;
	out = (since_unix % kTicksPerMs != 0 && since_unix < 0) ? ms - 1 : ms;
	return true;
}

}
