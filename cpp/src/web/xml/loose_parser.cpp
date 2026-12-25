// Domain: web-source
#include "portus/web/xml/loose_parser.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "portus/text.hpp"

#include "portus/web/text/utf8.hpp"
#include "web/xml/attributes.hpp"
#include "web/xml/doctype.hpp"

namespace portus::web::xml {

namespace {

constexpr std::size_t kMaxDepth = 100;
constexpr std::string_view kCdataStart = "<![CDATA[";

//\r\n と \r を \n にそろえる
std::string with_unix_newlines(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (std::size_t at = 0; at < text.size(); ++at) {
		if (text[at] != '\r') out += text[at];
		else if (at + 1 >= text.size() || text[at + 1] != '\n') out += '\n';
	}
	return out;
}

[[noreturn]] void fail_outside(const char* property) {
	throw std::runtime_error(std::string("Cannot read properties of undefined (reading '") + property + "')");
}

struct Tag {
	std::string name;		//名前空間を除いた名前
	std::string rest;		//名前の後ろ。無ければ書かれたとおりの全体
	bool may_have_attributes = true;
	std::size_t end = 0;	//終わりの ">" (<? では "?") の位置

	[[nodiscard]] bool has_attributes() const { return may_have_attributes && name != rest; }
};

class LooseParser {
public:
	LooseParser(std::string text, Cdata cdata) : text_(std::move(text)), cdata_(cdata), open_(1) {}

	Node parse() {
		while (at_ < text_.size()) {
			const std::string_view rest = std::string_view(text_).substr(at_);
			if (rest.front() != '<') read_text();
			else if (rest.starts_with("</")) close_tag();
			else if (rest.starts_with("<?")) read_instruction();
			else if (rest.starts_with("<!--")) at_ = end_of("-->", at_ + 4, "Comment is not closed.");
			else if (rest.starts_with("<!D")) at_ = skip_doctype(text_, at_) + 1;
			else if (rest.starts_with("<![")) read_cdata();
			else open_tag();
		}
		while (open_.size() > 1) close_element();
		return std::move(open_.front().node);
	}

private:
	struct OpenElement {
		std::string name;
		Node node;
	};

	[[nodiscard]] std::size_t end_of(std::string_view mark, std::size_t from, const char* error) const {
		const std::size_t found = text_.find(mark, from);
		if (found == std::string::npos) throw std::runtime_error(error);
		return found + mark.size();
	}

	void read_text() {
		const std::size_t end = std::min(text_.find('<', at_), text_.size());
		pending_text_.append(text_, at_, end - at_);
		at_ = end;
	}

	//溜めた文を、いま開いている要素に付ける。区切られた 1 続きごとに、前後の空白を除く
	void save_text() {
		if (pending_text_.empty()) return;
		if (is_outside_) fail_outside("child");
		open_.back().node.append_text(portus::ecma_trim(pending_text_));
		pending_text_.clear();
	}

	void close_element() {
		OpenElement done = std::move(open_.back());
		open_.pop_back();
		open_.back().node.add_child(done.name, std::move(done.node));
	}

	//名前は見ずに、いちばん内側の要素を閉じる
	void close_tag() {
		const std::size_t end = end_of(">", at_, "Closing Tag is not closed.");
		if (!is_outside_) save_text();
		if (open_.size() > 1) close_element();
		else is_outside_ = true;
		pending_text_.clear();
		at_ = end;
	}

	void read_instruction() {
		const std::optional<Tag> tag = read_tag(true);
		if (!tag) throw std::runtime_error("Pi Tag is not closed.");
		save_text();
		if (is_outside_) fail_outside("addChild");
		Node node;
		if (tag->has_attributes()) read_attributes(tag->rest, node);
		open_.back().node.add_child(tag->name, std::move(node));
		at_ = tag->end + 2;
	}

	void read_cdata() {
		constexpr std::string_view kEnd = "]]>";
		const std::size_t end = end_of(kEnd, at_, "CDATA is not closed.");
		save_text();
		if (is_outside_) fail_outside("tagname");
		//"<![CDATA[" の 9 文字があるものとして数えるので、"<![x]]>" のような短いものは、始めと終わりが逆になる
		std::size_t start = at_;
		for (std::size_t skipped = 0; skipped < kCdataStart.size() && start < text_.size();) {
			const std::size_t bytes = js::char_at(text_, start).bytes;
			skipped += bytes == 4 ? 2 : 1;
			start += bytes;
		}
		std::size_t stop = end - kEnd.size();
		if (start > stop) std::swap(start, stop);
		std::string inside = text_.substr(start, stop - start);
		if (cdata_ == Cdata::as_text) open_.back().node.append_text(inside);
		else open_.back().node.add_cdata(std::move(inside));
		at_ = end;
	}

	void open_tag() {
		std::optional<Tag> tag = read_tag(false);
		if (!tag) fail_outside("tagName");
		if (tag->name == "__cdata" || tag->name == "#text") throw std::runtime_error("Invalid tag name: " + tag->name);
		if (open_.size() > 1) save_text();
		pending_text_.clear();
		const bool is_empty = tag->rest.ends_with('/');
		if (is_empty) drop_slash(*tag);
		else if (open_.size() - 1 > kMaxDepth) throw std::runtime_error("Maximum nested tags exceeded");
		if (is_outside_) fail_outside("addChild");
		Node node;
		if (tag->has_attributes()) read_attributes(tag->rest, node);
		if (is_empty) open_.back().node.add_child(tag->name, std::move(node));
		else open_.push_back({ std::move(tag->name), std::move(node) });
		at_ = tag->end + 1;
	}

	static void drop_slash(Tag& tag) {
		if (tag.name.ends_with('/')) {
			tag.name.pop_back();
			tag.rest = tag.name;
		} else {
			tag.rest.pop_back();
		}
	}

	//"<" の次から、引用符の外にある終わりまで。終わりが無ければ nullopt
	[[nodiscard]] std::optional<Tag> read_tag(bool is_instruction) const {
		std::string inside;
		char quote = 0;
		for (std::size_t at = at_ + 1; at < text_.size(); ++at) {
			const char c = text_[at];
			if (quote != 0) {
				if (c == quote) quote = 0;
			} else if (c == '"' || c == '\'') {
				quote = c;
			} else if (is_instruction ? c == '?' && at + 1 < text_.size() && text_[at + 1] == '>' : c == '>') {
				return split_tag(inside, is_instruction, at);
			}
			inside += quote == 0 && c == '\t' ? ' ' : c;
		}
		return std::nullopt;
	}

	static Tag split_tag(const std::string& inside, bool is_instruction, std::size_t end) {
		std::size_t name_end = 0;
		while (name_end < inside.size() && js::whitespace_at(inside, name_end) == 0) name_end += js::char_at(inside, name_end).bytes;
		Tag tag{ .name = inside.substr(0, name_end), .rest = inside, .may_have_attributes = true, .end = end };
		if (name_end < inside.size()) {
			while (const std::size_t space = js::whitespace_at(inside, name_end)) name_end += space;
			tag.rest = inside.substr(name_end);
		}
		if (const std::size_t colon = tag.name.find(':'); !is_instruction && colon != std::string::npos) {
			tag.name.erase(0, colon + 1);
			tag.may_have_attributes = tag.name != std::string_view(inside).substr(colon + 1);
		}
		return tag;
	}

	const std::string text_;
	const Cdata cdata_;
	std::size_t at_ = 0;
	std::string pending_text_;
	std::vector<OpenElement> open_;		//先頭は、いちばん外側の要素を入れる名前の無い要素
	bool is_outside_ = false;			//閉じタグが余って、外側まで閉じてしまった
};

}

Node parse_loose(std::string_view text, Cdata cdata) {
	return LooseParser(with_unix_newlines(text), cdata).parse();
}

}
