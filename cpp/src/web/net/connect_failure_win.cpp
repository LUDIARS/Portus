// Domain: web-source
#include "web/net/connect_failure.hpp"

#include <winsock2.h>

namespace portus::web::net {

int last_connect_error() {
	return WSAGetLastError();
}

const char* connect_failure_name(int code) {
	switch (code) {
	case WSAECONNREFUSED: return "ECONNREFUSED";
	case WSAETIMEDOUT: return "ETIMEDOUT";
	case WSAEHOSTUNREACH: return "EHOSTUNREACH";
	case WSAENETUNREACH: return "ENETUNREACH";
	default: return "failed";
	}
}

}
