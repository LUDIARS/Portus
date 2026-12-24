// Domain: http-server
#include "body_limit.hpp"

#include <stdexcept>
#include <string>

namespace portus::detail {

std::size_t route_body_cap(const HttpServerOptions& options) {
	return options.max_route_body_bytes ? *options.max_route_body_bytes : options.max_body_bytes;
}

void validate_body_limits(const HttpServerOptions& options, const std::vector<RouteDef>& routes) {
	const std::size_t cap = route_body_cap(options);
	if (cap < options.max_body_bytes) {
		throw std::invalid_argument("max_route_body_bytes (" + std::to_string(cap) + ") is smaller than max_body_bytes ("
			+ std::to_string(options.max_body_bytes) + ")");
	}
	for (const RouteDef& route : routes) {
		if (route.max_body_bytes && *route.max_body_bytes > cap) {
			throw std::invalid_argument("route " + route.method + " " + route.path + ": body limit " + std::to_string(*route.max_body_bytes)
				+ " exceeds max_route_body_bytes (" + std::to_string(cap) + ")");
		}
	}
}

std::size_t body_limit_for(const HttpServerOptions& options, const RouteDef* route) {
	return route && route->max_body_bytes ? *route->max_body_bytes : options.max_body_bytes;
}

}
