// Domain: http-server
#include "static_file_os.hpp"

#include <chrono>
#include <system_error>

namespace portus::detail {

bool is_static_link(const std::filesystem::path&, const std::filesystem::file_status& status) {
	return std::filesystem::is_symlink(status);
}

bool static_modified_epoch_ms(const std::filesystem::path& path, std::int64_t& out) {
	std::error_code ec;
	const std::filesystem::file_time_type time = std::filesystem::last_write_time(path, ec);
	if (ec) return false;
	const auto system_time = std::chrono::file_clock::to_sys(time);
	out = std::chrono::floor<std::chrono::milliseconds>(system_time.time_since_epoch()).count();
	return true;
}

}
