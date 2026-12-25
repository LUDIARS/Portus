// Domain: web-source
#pragma once
//IP アドレスと、公開のインターネットのものかの判定
#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace portus::web::net {

struct IpAddress {
	enum class Family { v4, v6 };

	Family family = Family::v4;
	std::array<std::uint8_t, 16> bytes{};		//v4 は先頭の 4 つだけ

	bool operator==(const IpAddress&) const = default;
};

//"1.2.3.4" と "::1" の形だけ ([] は付けない)。ほかは nullopt
[[nodiscard]] std::optional<IpAddress> parse_ip_address(const std::string& text);
[[nodiscard]] std::string ip_address_text(const IpAddress& address);

//この PC・家や会社の中・VPN・予約済みなどの範囲ではないか。v4 を包んだ v6 は、中の v4 で決める
[[nodiscard]] bool is_public_address(const IpAddress& address);

}
