// Domain: web-source
#include "portus/web/text/nfkc.hpp"

#include <algorithm>
#include <optional>
#include <span>
#include <utility>

#include "web/text/nfkc_table.hpp"
#include "portus/web/text/utf8.hpp"

namespace portus::web::js {

namespace {

//互換文字と、濁点などの付いた文字を分ける
void append_parts(std::u32string& out, char32_t code_point) {
	const std::span runs(kNfkcRuns, kNfkcRunCount);
	const auto run = std::ranges::lower_bound(runs, code_point, {}, [](const NfkcRun& one) { return static_cast<char32_t>(one.last); });
	if (run != runs.end() && code_point >= run->first) {
		out += static_cast<char32_t>(static_cast<std::int64_t>(code_point) + run->delta);
		return;
	}
	const std::span texts(kNfkcTexts, kNfkcTextCount);
	const auto found = std::ranges::lower_bound(texts, code_point, {}, [](const NfkcText& one) { return static_cast<char32_t>(one.code_point); });
	if (found == texts.end() || found->code_point != code_point) {
		out += code_point;
		return;
	}
	const std::string_view text = found->text;
	for (std::size_t at = 0; at < text.size();) {
		const DecodedChar one = char_at(text, at);
		out += one.code_point;
		at += one.bytes;
	}
}

//結合文字の並びの順。ふつうの文字は 0
std::uint32_t rank_of(char32_t code_point) {
	const std::span ranks(kCombiningRanks, kCombiningRankCount);
	const auto run = std::ranges::lower_bound(ranks, code_point, {}, [](const CombiningRank& one) { return static_cast<char32_t>(one.last); });
	return run != ranks.end() && code_point >= run->first ? run->rank : 0;
}

//同じ文字に付く結合文字を、決まった順に並べ直す
void order_marks(std::u32string& parts) {
	for (auto at = parts.begin(); at != parts.end();) {
		if (rank_of(*at) == 0) {
			++at;
			continue;
		}
		const auto end = std::find_if(at, parts.end(), [](char32_t one) { return rank_of(one) == 0; });
		std::stable_sort(at, end, [](char32_t a, char32_t b) { return rank_of(a) < rank_of(b); });
		at = end;
	}
}

//ハングルの字母の組。1 つの音節になる
std::optional<char32_t> compose_syllable(char32_t first, char32_t second) {
	constexpr char32_t kSyllable = 0xAC00;
	constexpr char32_t kLead = 0x1100;
	constexpr char32_t kVowel = 0x1161;
	constexpr char32_t kTail = 0x11A7;
	constexpr char32_t kLeads = 19;
	constexpr char32_t kVowels = 21;
	constexpr char32_t kTails = 28;
	if (first >= kLead && first < kLead + kLeads && second >= kVowel && second < kVowel + kVowels) {
		return kSyllable + ((first - kLead) * kVowels + (second - kVowel)) * kTails;
	}
	const bool lacks_tail = first >= kSyllable && first < kSyllable + kLeads * kVowels * kTails && (first - kSyllable) % kTails == 0;
	if (lacks_tail && second > kTail && second < kTail + kTails) return first + (second - kTail);
	return std::nullopt;
}

std::optional<char32_t> compose(char32_t first, char32_t second) {
	const std::span pairs(kNfkcPairs, kNfkcPairCount);
	const auto key = std::pair<std::uint32_t, std::uint32_t>(first, second);
	const auto found = std::ranges::lower_bound(pairs, key, {}, [](const NfkcPair& one) { return std::pair(one.first, one.second); });
	if (found != pairs.end() && found->first == first && found->second == second) return found->composed;
	return compose_syllable(first, second);
}

//結合文字を、付いている文字と 1 つにする。間に同じ順か後の順の結合文字が残っていれば、1 つにしない
std::u32string joined(const std::u32string& parts) {
	constexpr std::uint32_t kBlocked = ~0U;		//付く相手がまだ無い
	std::u32string out;
	std::size_t base = 0;
	std::uint32_t last_rank = kBlocked;
	for (const char32_t code_point : parts) {
		const std::uint32_t rank = rank_of(code_point);
		const bool is_reachable = last_rank == 0 || last_rank < rank;
		if (const std::optional<char32_t> one = is_reachable ? compose(out[base], code_point) : std::nullopt) {
			out[base] = *one;
			continue;
		}
		if (rank == 0) base = out.size();
		if (rank == 0 || last_rank != kBlocked) last_rank = rank;
		out += code_point;
	}
	return out;
}

}

std::string nfkc(std::string_view text) {
	std::u32string parts;
	for (std::size_t at = 0; at < text.size();) {
		const DecodedChar found = char_at(text, at);
		append_parts(parts, found.code_point);
		at += found.bytes;
	}
	order_marks(parts);
	std::string out;
	for (const char32_t code_point : joined(parts)) append_utf8(out, code_point);
	return out;
}

}
