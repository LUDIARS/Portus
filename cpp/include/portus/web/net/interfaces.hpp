// Domain: web-source
#pragma once
//この端末の、いま動いているネットワークの差し込み口 (Node の os.networkInterfaces)
#include <string>
#include <vector>

namespace portus::web::net {

struct Interface {
	std::string name;						//Windows では「イーサネット」のような画面に出る名前
	bool is_loopback = false;
	std::vector<std::string> addresses;		//IPv4 と IPv6 の文字列 (%eth0 のような印は付けない)
};

[[nodiscard]] std::vector<Interface> active_interfaces();

}
