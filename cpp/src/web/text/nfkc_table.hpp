// Domain: web-source
#pragma once
//互換文字をそろえる表 (js/nfkc.cpp だけが使う)。どれも先頭の値の順。ハングルの音節は計算で出すので入れない
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace portus::web::js {

//first から last までの文字に delta を足すと、分解した文字になる
struct NfkcRun {
	std::uint32_t first;
	std::uint32_t last;
	std::int32_t delta;
};
extern const NfkcRun kNfkcRuns[];
extern const std::size_t kNfkcRunCount;

//2 文字以上に分かれるもの
struct NfkcText {
	std::uint32_t code_point;
	const char* text;
};
extern const NfkcText kNfkcTexts[];
extern const std::size_t kNfkcTextCount;

//結合文字の並びの順。同じ文字に付くものは rank の小さい順に並べ直す (0 の文字は載せない)
struct CombiningRank {
	std::uint32_t first;
	std::uint32_t last;
	std::uint32_t rank;
};
extern const CombiningRank kCombiningRanks[];
extern const std::size_t kCombiningRankCount;

//first の直後に second が続けば、1 文字の composed になる
struct NfkcPair {
	std::uint32_t first;
	std::uint32_t second;
	std::uint32_t composed;
};
extern const NfkcPair kNfkcPairs[];
extern const std::size_t kNfkcPairCount;

}
