// Domain: web-source
#pragma once
//ホスト名からアドレスを引く
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "portus/web/net/ip_address.hpp"

namespace portus::web::net {

//引けなかった。文面は Node と同じ ("getaddrinfo ENOTFOUND example.test")
class LookupError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

using HostLookup = std::function<std::vector<IpAddress>(const std::string& host)>;

//OS に聞く。答えが返るまで待つ (途中では止められない)
[[nodiscard]] std::vector<IpAddress> system_lookup(const std::string& host);

}
