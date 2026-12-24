// Domain: observability
#include "vestigium_os.hpp"

#include <unistd.h>

namespace portus::detail {

long current_process_id() { return static_cast<long>(getpid()); }

std::string describe_os_error(const std::error_code& error) { return error.message(); }

}
