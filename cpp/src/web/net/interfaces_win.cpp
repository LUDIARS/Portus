// Domain: web-source
//動いているインターフェースの一覧の Windows の側 (POSIX は interfaces_posix.cpp)
#include "interface_address.hpp"

#include <iphlpapi.h>

#include <filesystem>
#include <utility>
#include <vector>

#include "portus/web/net/interfaces.hpp"

namespace portus::web::net {

namespace {

std::string utf8_name(const wchar_t* name) {
	const std::u8string text = std::filesystem::path(name).u8string();
	return std::string(text.begin(), text.end());
}

}

std::vector<Interface> active_interfaces() {
	std::vector<Interface> out;
	constexpr int kAttempts = 4;	//調べている間にインターフェースが増えると、必要な大きさが変わる
	ULONG size = 16 * 1024;
	std::vector<unsigned char> buffer;
	ULONG result = ERROR_BUFFER_OVERFLOW;
	for (int attempt = 0; attempt < kAttempts && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
		buffer.resize(size);
		result = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
			// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetAdaptersAddresses はバイトの領域に構造体を並べて書く (§C2.5)
			nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
	}
	if (result != NO_ERROR) return out;
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): GetAdaptersAddresses はバイトの領域に構造体を並べて書く (§C2.5)
	for (const auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter; adapter = adapter->Next) {
		if (adapter->OperStatus != IfOperStatusUp) continue;
		Interface found;
		if (adapter->FriendlyName) found.name = utf8_name(adapter->FriendlyName);
		found.is_loopback = adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
		for (const auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
			if (auto text = address_text(unicast->Address.lpSockaddr)) found.addresses.push_back(std::move(*text));
		}
		out.push_back(std::move(found));
	}
	return out;
}

}
