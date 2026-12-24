// Domain: foundation-runtime
//FollowFile の OS によらない検査。ファイルを開いて読む側は follow_file_win.cpp / follow_file_posix.cpp
#include "follow_file.hpp"

#include <stdexcept>
#include <system_error>

namespace portus::detail {

const std::filesystem::path& validate_follow_path(const std::filesystem::path& path) {
	if (path.empty() || path.native().find(std::filesystem::path::value_type{}) != path.native().npos) {
		throw std::invalid_argument("FileFollower requires a nonempty path without NUL bytes");
	}
	return path;
}

void reject_non_regular_file() {
	throw std::system_error(std::make_error_code(std::errc::invalid_argument), "FileFollower requires a regular file");
}

}
