// Domain: foundation-runtime
#pragma once
//JSON の文字列の符号位置と UTF-8 の変換。JS の文字列は UTF-16 なので、対にならないサロゲートを
//WTF-8 (サロゲートも普通の 3 バイトの形で書く UTF-8 の一般化) で持ち、出力で JSON.stringify と同じ形に戻す
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace portus::detail {

inline constexpr std::uint32_t kHighSurrogateFirst = 0xD800;
inline constexpr std::uint32_t kLowSurrogateFirst = 0xDC00;
inline constexpr std::uint32_t kSurrogateLast = 0xDFFF;

constexpr bool is_high_surrogate(std::uint32_t unit) noexcept { return unit >= kHighSurrogateFirst && unit < kLowSurrogateFirst; }
constexpr bool is_low_surrogate(std::uint32_t unit) noexcept { return unit >= kLowSurrogateFirst && unit <= kSurrogateLast; }

//高位・低位のサロゲートの対が表す符号位置 (U+10000〜U+10FFFF)
constexpr std::uint32_t combine_surrogates(std::uint32_t high, std::uint32_t low) noexcept {
	return 0x10000 + ((high - kHighSurrogateFirst) << 10) + (low - kLowSurrogateFirst);
}

//cp (U+0000〜U+10FFFF) を UTF-8 で out の末尾に足す。U+D800〜U+DFFF は WTF-8 と同じ 3 バイト (ED A0 80〜ED BF BF)
void append_utf8(std::string& out, std::uint32_t cp);

//s[at] から WTF-8 で書いたサロゲート (ED、A0〜BF、80〜BF の 3 バイト) が始まればその符号単位 (0xD800〜0xDFFF)、無ければ 0
//  出力の 1 バイトごとに呼ぶので、先頭が ED でなければすぐ返す
inline std::uint32_t wtf8_surrogate_at(std::string_view s, std::size_t at) noexcept {
	constexpr unsigned char kLead = 0xED;	//U+D000〜U+DFFF の 3 バイト形の先頭
	constexpr unsigned char kSecondFirst = 0xA0;	//先頭 ED の後ろが A0〜BF なら U+D800〜U+DFFF
	constexpr unsigned char kContinuationFirst = 0x80;
	constexpr unsigned char kContinuationLast = 0xBF;
	if (at >= s.size() || static_cast<unsigned char>(s[at]) != kLead || s.size() - at < 3) return 0;
	const unsigned char second = static_cast<unsigned char>(s[at + 1]);
	const unsigned char third = static_cast<unsigned char>(s[at + 2]);
	if (second < kSecondFirst || second > kContinuationLast || third < kContinuationFirst || third > kContinuationLast) return 0;
	return 0xD000u | (static_cast<std::uint32_t>(second & 0x3F) << 6) | static_cast<std::uint32_t>(third & 0x3F);
}

}
