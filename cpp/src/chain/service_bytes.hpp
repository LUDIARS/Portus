// Domain: service-chain
#pragma once
//フレームの符号化で使う big-endian の書き込みと、lorica::byte_reader への橋渡し、error の message の長さ
#include <concepts>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

#include <lorica/byte_reader.hpp>

namespace portus::service_detail {

inline constexpr std::size_t kMaxErrorMessageBytes = 1024;

//UTF-8 の文字の途中で切らない
inline std::string_view truncate_text(std::string_view text, std::size_t most) {
	if (text.size() <= most) return text;
	std::size_t end = most;
	while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
	return text.substr(0, end);
}

template <std::unsigned_integral T>
void put_big_endian(std::string& out, T value) {
	for (std::size_t i = sizeof(T); i-- > 0;) out.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
}

inline lorica::byte_reader reader_of(std::string_view text) {
	return lorica::byte_reader(std::as_bytes(std::span<const char>(text.data(), text.size())));
}

}
