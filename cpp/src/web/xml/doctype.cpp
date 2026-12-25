// Domain: web-source
#include "web/xml/doctype.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

#include "portus/web/text/utf8.hpp"

namespace portus::web::xml {

namespace {

struct Range {
	char32_t first;
	char32_t last;
};

//名前の 1 文字目に使えるもの
constexpr std::array<Range, 15> kNameStart = { {
	{ ':', ':' }, { 'A', 'Z' }, { 'a', 'z' }, { '_', '_' }, { 0xC0, 0xD6 }, { 0xD8, 0xF6 }, { 0xF8, 0x2FF }, { 0x370, 0x37D }, { 0x37F, 0x1FFF }, { 0x200C, 0x200D },
	{ 0x2070, 0x218F }, { 0x2C00, 0x2FEF }, { 0x3001, 0xD7FF }, { 0xF900, 0xFDCF }, { 0xFDF0, 0xFFFD },
} };
//2 文字目からは、これも使える
constexpr std::array<Range, 6> kNameMore = { { { '-', '-' }, { '.', '.' }, { '0', '9' }, { 0xB7, 0xB7 }, { 0x300, 0x36F }, { 0x203F, 0x2040 } } };

template <std::size_t N>
bool is_in(const std::array<Range, N>& ranges, char32_t c) {
	return std::ranges::any_of(ranges, [c](const Range& range) { return c >= range.first && c <= range.last; });
}

bool is_name(std::string_view text) {
	for (std::size_t at = 0; at < text.size();) {
		const js::DecodedChar found = js::char_at(text, at);
		if (!is_in(kNameStart, found.code_point) && !(at > 0 && is_in(kNameMore, found.code_point))) return false;
		at += found.bytes;
	}
	return !text.empty();
}

[[noreturn]] void fail(const std::string& message) {
	throw std::runtime_error(message);
}

class DoctypeView {
public:
	DoctypeView(std::string_view text, std::size_t at) : text_(text), at_(at) {}

	std::size_t find_end() {
		constexpr std::string_view kKeyword = "<!DOCTYPE";
		if (!text_.substr(at_).starts_with(kKeyword)) fail("Invalid Tag instead of DOCTYPE");
		int open_brackets = 1;
		bool has_body = false;
		bool is_comment = false;
		for (at_ += kKeyword.size(); at_ < text_.size(); ++at_) {
			const char c = text_[at_];
			if (c == '<' && !is_comment) {
				if (text_.substr(at_).starts_with("<!--")) is_comment = true;
				else if (!has_body || !skip_declaration()) fail("Invalid DOCTYPE");
				++open_brackets;
			} else if (c == '>') {
				if (is_comment && !text_.substr(0, at_).ends_with("--")) continue;
				is_comment = false;
				if (--open_brackets == 0) return at_;
			} else if (c == '[') {
				has_body = true;
			}
		}
		fail("Unclosed DOCTYPE");
	}

private:
	//宣言の終わりの ">" より手前で止まる。知らない宣言なら false
	bool skip_declaration() {
		if (skip_word("<!ENTITY")) skip_entity();
		else if (skip_word("<!ELEMENT")) skip_element();
		else if (skip_word("<!NOTATION")) skip_notation();
		else if (!skip_word("<!ATTLIST")) return false;
		--at_;		//呼んだ側が 1 つ進める
		return true;
	}

	void skip_entity() {
		skip_spaces();
		const std::size_t start = at_;
		while (at_ < text_.size() && js::whitespace_at(text_, at_) == 0 && !is_quote()) at_ += js::char_at(text_, at_).bytes;
		const std::string name(text_.substr(start, at_ - start));
		if (!is_name(name)) fail("Invalid entity name " + name);
		skip_spaces();
		if (next_word() == "SYSTEM") fail("External entities are not supported");
		if (at_ < text_.size() && text_[at_] == '%') fail("Parameter entities are not supported");
		skip_quoted("entity");
	}

	void skip_element() {
		skip_spaces();
		const std::string name = take_until_space();
		if (!is_name(name)) fail("Invalid element name: \"" + name + "\"");
		skip_spaces();
		if (skip_word("EMPTY") || skip_word("ANY")) return;
		if (!skip_word("(")) fail("Invalid Element Expression, found \"" + shown_char() + "\"");
		at_ = text_.find(')', at_);
		if (at_ == std::string_view::npos) fail("Unterminated content model");
	}

	void skip_notation() {
		skip_spaces();
		const std::string name = take_until_space();
		if (!is_name(name)) fail("Invalid entity name " + name);
		skip_spaces();
		const std::string kind = next_word();
		if (kind != "SYSTEM" && kind != "PUBLIC") fail("Expected SYSTEM or PUBLIC, found \"" + kind + "\"");
		at_ += kind.size();
		skip_spaces();
		if (kind == "SYSTEM") {
			if (skip_quoted("systemIdentifier").empty()) fail("Missing mandatory system identifier for SYSTEM notation");
			return;
		}
		skip_quoted("publicIdentifier");
		skip_spaces();
		if (at_ < text_.size() && is_quote()) skip_quoted("systemIdentifier");
	}

	std::string_view skip_quoted(const char* what) {
		if (at_ >= text_.size() || !is_quote()) fail("Expected quoted string, found \"" + shown_char() + "\"");
		const std::size_t start = at_ + 1;
		const std::size_t end = text_.find(text_[at_], start);
		if (end == std::string_view::npos) fail(std::string("Unterminated ") + what + " value");
		at_ = end + 1;
		return text_.substr(start, end - start);
	}

	bool skip_word(std::string_view word) {
		if (!text_.substr(std::min(at_, text_.size())).starts_with(word)) return false;
		at_ += word.size();
		return true;
	}
	void skip_spaces() {
		while (const std::size_t space = js::whitespace_at(text_, at_)) at_ += space;
	}
	std::string take_until_space() {
		const std::size_t start = at_;
		while (at_ < text_.size() && js::whitespace_at(text_, at_) == 0) at_ += js::char_at(text_, at_).bytes;
		return std::string(text_.substr(start, at_ - start));
	}
	//次の 6 文字を大文字にしたもの
	[[nodiscard]] std::string next_word() const {
		constexpr std::size_t kLength = 6;
		std::string word;
		std::size_t at = at_;
		for (std::size_t i = 0; i < kLength && at < text_.size(); ++i) {
			const std::size_t bytes = js::char_at(text_, at).bytes;
			word += text_.substr(at, bytes);
			at += bytes;
		}
		for (char& c : word) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
		return word;
	}
	[[nodiscard]] bool is_quote() const { return text_[at_] == '"' || text_[at_] == '\''; }
	[[nodiscard]] std::string shown_char() const {
		return at_ < text_.size() ? std::string(text_.substr(at_, js::char_at(text_, at_).bytes)) : "undefined";
	}

	std::string_view text_;
	std::size_t at_;
};

}

std::size_t skip_doctype(std::string_view text, std::size_t at) {
	return DoctypeView(text, at).find_end();
}

}
