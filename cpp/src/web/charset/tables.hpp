// Domain: web-source
#pragma once
//文字コードの表 (*_table.cpp は自動生成)
#include <cstddef>
#include <iterator>
#include <string_view>

namespace portus::web::charset {

inline constexpr char16_t kReplacement = 0xFFFD;	//表に無い文字

//JIS X 0208 の区点。1 区〜94 区は 3 つの日本語の文字コードに共通、それより後ろは Shift_JIS だけにある
inline constexpr std::size_t kJisRowCount = 120;
inline constexpr std::size_t kJisCellCount = 94;
extern const char16_t kJisRows[kJisRowCount][kJisCellCount + 1];

//1 バイトの文字コードの 0x80 から上
inline constexpr std::size_t kSingleByteCount = 128;
extern const char16_t kSingleByteTables[][kSingleByteCount + 1];

enum class Encoding { utf8, utf16le, utf16be, shift_jis, euc_jp, iso2022_jp, single_byte };

struct LabelView {
	std::string_view name;
	Encoding encoding;
	std::size_t table;	//single_byte のときの、kSingleByteTables の番号
};
extern const LabelView kLabels[];
extern const std::size_t kLabelCount;

}
