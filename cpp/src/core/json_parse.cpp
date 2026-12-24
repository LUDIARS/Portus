// Domain: foundation-runtime
#include "portus/json.hpp"
#include "json_number.hpp"
#include "json_object_builder.hpp"
#include "json_parse_meter.hpp"
#include "json_wtf8.hpp"

#include <lorica/checked_size.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

//JSON の解析。上限は JsonParseMeter が数え、構文はここで見る
namespace portus {

namespace {

constexpr unsigned char kFirstUnescaped = 0x20;	//これ未満の生の文字は文字列に置けない
constexpr std::uint32_t kReplacementCharacter = 0xFFFD;

//値の先頭に置ける文字。他の文字は値を数える前に構文の誤りにする
constexpr bool starts_value(char c) noexcept {
	return c == '{' || c == '[' || c == '"' || c == 't' || c == 'f' || c == 'n' || c == '-' || (c >= '0' && c <= '9');
}

class Parser {
public:
	Parser(std::string_view text, const JsonParseLimits& limits)
		: s_(text), meter_(limits), keep_lone_surrogates_(limits.lone_surrogates == JsonLoneSurrogate::keep) {}

	Json run() {
		Json value = parse_value(0);
		skip_space();
		if (pos_ != s_.size()) fail("trailing characters");
		return value;
	}

private:
	[[noreturn]] void fail(const char* what) const {
		throw JsonError(std::string("invalid json: ") + what + " at " + std::to_string(pos_));
	}

	//上限に掛かったら JsonLimitError。構文の誤り (JsonError) と分け、どの上限かを limit() で読めるようにする
	void admit(std::optional<JsonLimit> hit) const {
		if (hit) throw JsonLimitError(*hit, std::string("invalid json: ") + detail::json_limit_text(*hit) + " at " + std::to_string(pos_));
	}

	//要素をもう 1 個置けるようにする。満杯なら倍 (空なら 1) に広げ、広げる前に新しい置き場の大きさを計上する
	//  置き場を自分で広げるので、計上する量が標準ライブラリの伸ばし方 (1.5 倍・2 倍) に左右されない
	template <class Slot, class Slots>
	void make_room(Slots& slots) {
		if (slots.size() < slots.capacity()) return;
		const std::optional<std::size_t> next =
			slots.capacity() == 0 ? std::optional<std::size_t>(1) : lorica::checked_multiply(slots.capacity(), std::size_t{ 2 });
		if (!next) throw std::length_error("json: too many members");	//置き場の上限 (max_size) より先には来ない
		admit(meter_.admit_slots(*next, sizeof(Slot)));
		slots.reserve(*next);
	}

	void skip_space() {
		while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_;
	}

	bool consume(std::string_view word) {
		if (s_.compare(pos_, word.size(), word) != 0) return false;
		pos_ += word.size();
		return true;
	}

	Json parse_value(std::size_t depth) {
		admit(meter_.admit_depth(depth));
		skip_space();
		if (pos_ >= s_.size()) fail("unexpected end");

		const char c = s_[pos_];
		if (!starts_value(c)) fail("unexpected character");
		admit(meter_.admit_value());
		if (c == '{') return parse_object(depth);
		if (c == '[') return parse_array(depth);
		if (c == '"') return Json(parse_string());
		if (consume("true")) return Json(true);
		if (consume("false")) return Json(false);
		if (consume("null")) return Json(nullptr);
		return parse_number();
	}

	//同じキーは後勝ちで、最初に現れた位置に置く (JSON.parse と同じ)。索引は木なので、衝突を狙ったキーでも 2 乗時間にならない
	Json parse_object(std::size_t depth) {
		admit(meter_.admit_index());
		detail::JsonObjectBuilder object;
		++pos_;
		skip_space();
		if (pos_ < s_.size() && s_[pos_] == '}') {
			++pos_;
			return object.take();
		}
		for (;;) {
			skip_space();
			if (pos_ >= s_.size() || s_[pos_] != '"') fail("expected key");
			std::string key = parse_string();
			skip_space();
			if (pos_ >= s_.size() || s_[pos_] != ':') fail("expected ':'");
			++pos_;
			Json value = parse_value(depth + 1);

			const detail::JsonObjectBuilder::Slot slot = object.locate(key);
			if (slot.existing) {
				*slot.existing = std::move(value);
			} else {
				make_room<Json::Member>(object);
				admit(meter_.admit_key());
				object.append_at(slot, std::move(key), std::move(value));
			}

			skip_space();
			if (pos_ >= s_.size()) fail("unexpected end");
			if (s_[pos_] == ',') { ++pos_; continue; }
			if (s_[pos_] == '}') { ++pos_; return object.take(); }
			fail("expected ',' or '}'");
		}
	}

	Json parse_array(std::size_t depth) {
		Json::Array items;
		++pos_;
		skip_space();
		if (pos_ < s_.size() && s_[pos_] == ']') {
			++pos_;
			return Json::array();
		}
		for (;;) {
			Json item = parse_value(depth + 1);
			make_room<Json>(items);
			items.push_back(std::move(item));
			skip_space();
			if (pos_ >= s_.size()) fail("unexpected end");
			if (s_[pos_] == ',') { ++pos_; continue; }
			if (s_[pos_] == ']') { ++pos_; return Json(std::move(items)); }
			fail("expected ',' or ']'");
		}
	}

	std::uint32_t parse_hex4() {
		if (pos_ + 4 > s_.size()) fail("bad \\u escape");
		std::uint32_t v = 0;
		for (int i = 0; i < 4; ++i) {
			const char c = s_[pos_++];
			v <<= 4;
			if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
			else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
			else fail("bad \\u escape");
		}
		return v;
	}

	//対にならないサロゲートの符号単位を、残す (WTF-8 で書く) か U+FFFD に置き換える
	std::uint32_t lone_surrogate(std::uint32_t unit) const noexcept {
		return keep_lone_surrogates_ ? unit : kReplacementCharacter;
	}

	//pos_ の '"' の後ろから、閉じる引用符か生の制御文字の手前までの長さ。どちらも無ければ末尾まで
	//  エスケープは復号すると短くなるので、復号後の長さの上限になる。制御文字で止めるので、閉じていない文字列を
	//  本文の末尾まで計上して予算切れにせず、構文の誤りとして返せる
	std::size_t quoted_length() const {
		const std::size_t start = pos_ + 1;
		std::size_t i = start;
		while (i < s_.size() && s_[i] != '"' && static_cast<unsigned char>(s_[i]) >= kFirstUnescaped) i += s_[i] == '\\' ? 2 : 1;
		return (std::min)(i, s_.size()) - start;
	}

	std::string parse_string() {
		std::string out;
		if (meter_.measures_text()) {
			//予算には確保する前に計上する
			const std::size_t source_bytes = quoted_length();
			admit(meter_.admit_text(source_bytes));
			out.reserve(source_bytes);
		}
		++pos_;
		for (;;) {
			if (pos_ >= s_.size()) fail("unterminated string");
			const char c = s_[pos_++];
			if (c == '"') return out;
			if (static_cast<unsigned char>(c) < kFirstUnescaped) fail("control character in string");
			if (c != '\\') {
				out.push_back(c);
				continue;
			}
			if (pos_ >= s_.size()) fail("unterminated string");
			const char e = s_[pos_++];
			switch (e) {
			case '"': out.push_back('"'); break;
			case '\\': out.push_back('\\'); break;
			case '/': out.push_back('/'); break;
			case 'b': out.push_back('\b'); break;
			case 'f': out.push_back('\f'); break;
			case 'n': out.push_back('\n'); break;
			case 'r': out.push_back('\r'); break;
			case 't': out.push_back('\t'); break;
			case 'u': {
				std::uint32_t cp = parse_hex4();
				if (detail::is_high_surrogate(cp)) {
					//後ろが低位サロゲートのときだけ対として読む。そうでなければ後ろのエスケープは
					//読み戻して普通に解釈させる (JSON.parse は両方の符号単位を残すので、捨てると文字が消える)
					const std::size_t back = pos_;
					std::uint32_t low = 0;
					if (consume("\\u")) low = parse_hex4();
					if (detail::is_low_surrogate(low)) {
						cp = detail::combine_surrogates(cp, low);
					} else {
						pos_ = back;
						cp = lone_surrogate(cp);
					}
				} else if (detail::is_low_surrogate(cp)) {
					cp = lone_surrogate(cp);
				}
				detail::append_utf8(out, cp);
				break;
			}
			default: fail("bad escape");
			}
		}
	}

	Json parse_number() {
		const std::size_t start = pos_;
		if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
		const std::size_t digits = pos_;
		while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
		if (pos_ == digits) fail("unexpected character");
		if (s_[digits] == '0' && pos_ - digits > 1) fail("leading zero");
		if (pos_ < s_.size() && s_[pos_] == '.') {
			++pos_;
			const std::size_t frac = pos_;
			while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
			if (pos_ == frac) fail("bad number");
		}
		if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
			++pos_;
			if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
			const std::size_t exp = pos_;
			while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
			if (pos_ == exp) fail("bad number");
		}
		//字句は文法を通ったので、写さずにそのまま読む (ロケールに依らない)
		const std::optional<double> value = detail::read_json_number(s_.substr(start, pos_ - start));
		if (!value) fail("bad number");
		return Json(*value);
	}

	std::string_view s_;
	detail::JsonParseMeter meter_;
	bool keep_lone_surrogates_;
	std::size_t pos_ = 0;
};

}

Json Json::parse(std::string_view text, const JsonParseLimits& limits) {
	//本文は呼び出し側の持ち物なので予算には計上しない。長さだけ解析の前に見る
	if (text.size() > limits.max_bytes) {
		throw JsonLimitError(JsonLimit::bytes,
			std::string("invalid json: ") + detail::json_limit_text(JsonLimit::bytes) + " at " + std::to_string(limits.max_bytes));
	}
	return Parser(text, limits).run();
}

Json Json::parse(std::string_view text, std::size_t max_depth) {
	JsonParseLimits limits;
	limits.max_depth = max_depth;
	return parse(text, limits);
}

}
