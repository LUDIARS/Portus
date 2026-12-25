// Domain: web-source
#include "web/net/connect_failure.hpp"

#include <cerrno>

namespace portus::web::net {

int last_connect_error() {
	return errno;
}

const char* connect_failure_name(int code) {
	switch (code) {
	case ECONNREFUSED: return "ECONNREFUSED";
	case ETIMEDOUT: return "ETIMEDOUT";
	case EHOSTUNREACH: return "EHOSTUNREACH";
	case ENETUNREACH: return "ENETUNREACH";
	default: return "failed";
	}
}

}
