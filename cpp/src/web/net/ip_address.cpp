// Domain: web-source
#include "portus/web/net/ip_address.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <cstddef>
#include <span>

namespace portus::web::net {

namespace {

struct Block {
	std::uint32_t base;
	int prefix;
};

constexpr std::uint32_t v4(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
	return a << 24 | b << 16 | c << 8 | d;
}

constexpr Block kBlockedV4[] = {
	{ v4(0, 0, 0, 0), 8 },
	{ v4(10, 0, 0, 0), 8 },
	{ v4(100, 64, 0, 0), 10 },		//回線事業者の中と Tailscale
	{ v4(127, 0, 0, 0), 8 },
	{ v4(169, 254, 0, 0), 16 },		//同じ回線の中だけ。クラウドの管理用の口もここ
	{ v4(172, 16, 0, 0), 12 },
	{ v4(192, 0, 0, 0), 24 },
	{ v4(192, 168, 0, 0), 16 },
	{ v4(198, 18, 0, 0), 15 },
	{ v4(224, 0, 0, 0), 4 },
	{ v4(240, 0, 0, 0), 4 },
};

bool is_public_v4(std::uint32_t address) {
	return std::ranges::none_of(kBlockedV4, [&](const Block& block) { return (address ^ block.base) >> (32 - block.prefix) == 0; });
}

std::uint32_t v4_at(const IpAddress& address, std::size_t offset) {
	return v4(address.bytes[offset], address.bytes[offset + 1], address.bytes[offset + 2], address.bytes[offset + 3]);
}

bool starts_with(const IpAddress& address, std::span<const std::uint8_t> prefix) {
	return std::ranges::equal(std::span(address.bytes).first(prefix.size()), prefix);
}

//下の 32 ビットに v4 を包む形: ::a.b.c.d、::ffff:a.b.c.d、::ffff:0:a.b.c.d、64:ff9b::a.b.c.d (NAT64)
bool wraps_v4(const IpAddress& address) {
	constexpr std::size_t kPrefixBytes = 12;
	constexpr std::array<std::uint8_t, kPrefixBytes> kPrefixes[] = {
		{},
		{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF },
		{ 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0 },
		{ 0, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0 },
	};
	return std::ranges::any_of(kPrefixes, [&](const auto& prefix) { return starts_with(address, prefix); });
}

bool is_public_v6(const IpAddress& address) {
	constexpr std::uint8_t kSixToFour[] = { 0x20, 0x02 };			//中の v4 へ中継される
	constexpr std::uint8_t kTeredo[] = { 0x20, 0x01, 0, 0 };		//同じく
	if (wraps_v4(address)) return is_public_v4(v4_at(address, 12));
	//公開の範囲は 2000::/3 だけ
	return (address.bytes[0] & 0xE0) == 0x20 && !starts_with(address, kSixToFour) && !starts_with(address, kTeredo);
}

}

std::optional<IpAddress> parse_ip_address(const std::string& text) {
	IpAddress out;
	if (inet_pton(AF_INET, text.c_str(), out.bytes.data()) == 1) return out;
	out.family = IpAddress::Family::v6;
	if (inet_pton(AF_INET6, text.c_str(), out.bytes.data()) == 1) return out;
	return std::nullopt;
}

std::string ip_address_text(const IpAddress& address) {
	char text[INET6_ADDRSTRLEN] = {};
	const int family = address.family == IpAddress::Family::v4 ? AF_INET : AF_INET6;
	return inet_ntop(family, address.bytes.data(), text, sizeof text) ? text : "";
}

bool is_public_address(const IpAddress& address) {
	return address.family == IpAddress::Family::v4 ? is_public_v4(v4_at(address, 0)) : is_public_v6(address);
}

}
