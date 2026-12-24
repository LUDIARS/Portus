// Domain: web-source
//動いているインターフェースの一覧の POSIX の側 (Windows は interfaces_win.cpp)
#include <ifaddrs.h>
#include <net/if.h>

#include <algorithm>
#include <memory>
#include <utility>

#include "interface_address.hpp"
#include "portus/web/net/interfaces.hpp"

namespace portus::web::net {

std::vector<Interface> active_interfaces() {
	std::vector<Interface> out;
	ifaddrs* list = nullptr;
	if (getifaddrs(&list) != 0) return out;
	const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> owned(list, freeifaddrs);
	for (const ifaddrs* entry = list; entry; entry = entry->ifa_next) {
		if (!(entry->ifa_flags & IFF_UP) || !(entry->ifa_flags & IFF_RUNNING)) continue;
		std::optional<std::string> text = address_text(entry->ifa_addr);
		if (!text) continue;
		//1 つのアドレスごとに 1 行で返るので、同じ名前をまとめる
		auto found = std::ranges::find(out, entry->ifa_name, &Interface::name);
		if (found == out.end()) found = out.insert(out.end(), { entry->ifa_name, (entry->ifa_flags & IFF_LOOPBACK) != 0, {} });
		found->addresses.push_back(std::move(*text));
	}
	return out;
}

}
