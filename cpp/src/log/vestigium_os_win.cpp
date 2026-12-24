// Domain: observability
#include "vestigium_os.hpp"

#include <process.h>

namespace portus::detail {

long current_process_id() { return static_cast<long>(_getpid()); }

std::string describe_os_error(const std::error_code& error) {
	if (error.category() == std::system_category()) return "system error " + std::to_string(error.value());
	return error.message();
}

}
