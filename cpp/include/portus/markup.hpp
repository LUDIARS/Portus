// Domain: foundation-runtime
#pragma once
//HTML を HTML の形で書き、値を入る場所に合わせてエスケープする (spec/feature/html-markup.md)
//
//	using namespace portus::markup;
//	html(R"(<a href="/items/{}" class="{}">{}</a>)", id, css, title)
//
//  ひな形はコンパイル時に読む。閉じ忘れ、引用符の無い属性、onclick などの属性、script と style の中の値、値の数の違いはコンパイルが通らない
//  エスケープせずに入るのは Html だけで、Html は html() だけが作る。外から来た文字列がタグになる道は無い
//  ほかの公開ヘッダと違い、C++20 以降が要る (consteval)
#include <array>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>

#if !defined(__cpp_consteval)
#error "portus/markup.hpp needs C++20 (consteval)"
#endif

//portus::html (http.hpp) は HTML の応答を作る別の関数。名前を分けるため、名前空間を分ける
namespace portus::markup {

class Html;
template <class... Values>
struct Template;
template <class... Values>
Html html(Template<std::type_identity_t<Values>...> source, const Values&... values);

//でき上がった HTML
class Html {
public:
	Html() = default;
	const std::string& str() const { return text_; }
	bool empty() const { return text_.empty(); }
	Html& operator+=(const Html& more) {
		text_ += more.text_;
		return *this;
	}

private:
	template <class... Values>
	friend Html html(Template<std::type_identity_t<Values>...> source, const Values&... values);
	std::string text_;
};

//値の無い属性。真のときだけ出る: html(R"(<option {}>x</option>)", selected(is_current))
struct Flag {
	consteval Flag(const char* attribute) : name(attribute) {
		if (name.empty() || name.starts_with("on")) throw "this attribute may not be a flag";
		for (const char c : name) {
			if (!((c >= 'a' && c <= 'z') || c == '-')) throw "a flag is a lower-case attribute name";
		}
	}
	constexpr Flag operator()(bool enabled) const {
		Flag copy = *this;
		copy.on = enabled;
		return copy;
	}
	std::string_view name;
	bool on = true;
};
inline constexpr Flag selected{ "selected" }, checked{ "checked" }, disabled{ "disabled" }, hidden{ "hidden" }, open{ "open" };

//href・src・action などに入れるアドレスの全体。/ で始まる同じサイトの中か、http(s) だけを通す
//  javascript: や //host、空白と制御文字を含むものは "#" にする
class Link {
public:
	explicit Link(std::string address);
	const std::string& str() const { return address_; }

private:
	std::string address_;
};

namespace detail {

//{} の立つ場所。link はアドレスの全体、part はアドレスの一部 (percent-encode する)
enum class Slot { text, attribute, link, part, flag };
struct Place {
	std::size_t at = 0;
	Slot slot = Slot::text;
};

template <class T>
inline constexpr bool is_text = std::is_convertible_v<const T&, std::string_view>
	|| (std::is_arithmetic_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char>);

template <class T>
consteval bool fits(Slot slot) {
	if constexpr (std::is_same_v<T, Html>) return slot == Slot::text;
	else if constexpr (std::is_same_v<T, Flag>) return slot == Slot::flag;
	else if constexpr (std::is_same_v<T, Link>) return slot == Slot::link;
	else return is_text<T> && (slot == Slot::text || slot == Slot::attribute || slot == Slot::part);
}

constexpr bool one_of(std::string_view name, std::initializer_list<std::string_view> names) {
	for (const auto entry : names) {
		if (entry == name) return true;
	}
	return false;
}

//ひな形を 1 度だけ読む。誤りの説明か、正しければ nullptr
template <std::size_t Count>
class Reader {
public:
	constexpr Reader(std::string_view source, std::array<Place, Count>& places) : source_(source), places_(places) {}

	constexpr const char* read() {
		while (at_ < source_.size()) {
			const char* wrong = source_[at_] == '<' ? tag() : text();
			if (wrong) return wrong;
		}
		if (depth_) return "a tag that is not closed";
		return found_ == Count ? nullptr : "fewer {} than values";
	}

private:
	static constexpr std::size_t max_depth = 32;

	constexpr bool ahead(std::string_view expected) const { return source_.substr(at_).starts_with(expected); }
	constexpr bool ended() const { return at_ == source_.size(); }

	constexpr const char* place(Slot slot) {
		if (found_ == Count) return "more {} than values";
		places_[found_++] = Place{ at_, slot };
		at_ += 2;
		return nullptr;
	}

	constexpr std::string_view name() {
		const auto start = at_;
		while (!ended() && ((source_[at_] >= 'a' && source_[at_] <= 'z') || (source_[at_] >= '0' && source_[at_] <= '9') || source_[at_] == '-')) ++at_;
		return source_.substr(start, at_ - start);
	}

	constexpr const char* text() {
		if (ahead("{}")) {
			if (depth_ && one_of(stack_[depth_ - 1], { "script", "style" })) return "a value inside <script> or <style>";
			return place(Slot::text);
		}
		if (one_of(source_.substr(at_, 1), { "{", "}", ">" })) return "a stray { } or >";
		++at_;
		return nullptr;
	}

	constexpr const char* tag() {
		constexpr std::string_view doctype = "<!doctype html>";
		if (ahead(doctype)) {
			at_ += doctype.size();
			return nullptr;
		}
		++at_;
		if (ahead("/")) return closing_tag();
		const auto opened = name();
		if (opened.empty()) return "a tag needs a lower-case name";
		for (bool more = true; more;) {
			if (const char* wrong = attribute(more)) return wrong;
		}
		if (one_of(opened, { "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr" })) return nullptr;
		if (depth_ == max_depth) return "nested too deeply";
		stack_[depth_++] = opened;
		return nullptr;
	}

	constexpr const char* closing_tag() {
		++at_;
		const auto closed = name();
		if (!ahead(">")) return "a broken closing tag";
		if (!depth_ || stack_[depth_ - 1] != closed) return "a closing tag that does not match";
		++at_;
		--depth_;
		return nullptr;
	}

	//属性を 1 つ読む。タグの終わりなら more を偽にする
	constexpr const char* attribute(bool& more) {
		const auto before = at_;
		while (!ended() && one_of(source_.substr(at_, 1), { " ", "\n", "\t" })) ++at_;
		if (ended()) return "a tag that never ends";
		if (source_[at_] == '>') {
			++at_;
			more = false;
			return nullptr;
		}
		if (at_ == before) return "attributes need a space between them";
		if (ahead("{}")) return place(Slot::flag);
		const auto key = name();
		if (key.empty()) return "a broken attribute name";
		if (key.starts_with("on")) return "event handler attributes are not allowed";
		if (!ahead("=")) return nullptr;
		++at_;
		if (!ahead("\"")) return "attribute values need double quotes";
		++at_;
		return value(key);
	}

	constexpr const char* value(std::string_view key) {
		const auto start = at_;
		const bool address = one_of(key, { "href", "src", "action", "formaction", "poster", "cite", "data-src" });
		while (!ended() && source_[at_] != '"') {
			if (ahead("{}")) {
				if (one_of(key, { "style", "srcdoc", "srcset" })) return "a value in this attribute is not allowed";
				const bool whole = address && at_ == start;
				//途中の値は、同じサイトと決まったアドレスの続きにだけ入れる
				if (address && !whole && (source_[start] != '/' || source_[start + 1] == '/')) return "an address with values must start with /";
				if (const char* wrong = place(!address ? Slot::attribute : whole ? Slot::link : Slot::part)) return wrong;
				if (whole && !ahead("\"")) return "a whole address takes no more text";
				continue;
			}
			if (one_of(source_.substr(at_, 1), { "{", "}", "<" })) return "a stray character in an attribute";
			++at_;
		}
		if (ended()) return "an attribute value that never ends";
		++at_;
		return nullptr;
	}

	std::string_view source_;
	std::array<Place, Count>& places_;
	std::array<std::string_view, max_depth> stack_{};
	std::size_t depth_ = 0;
	std::size_t found_ = 0;
	std::size_t at_ = 0;
};

//& < > " ' を文字参照にして足す。part ならその前に encodeURIComponent と同じ符号化をする
void append_text(std::string& out, Slot slot, std::string_view text);

template <class T>
void append(std::string& out, Slot slot, const T& value) {
	if constexpr (std::is_same_v<T, Html>) out += value.str();
	else if constexpr (std::is_same_v<T, Link>) append_text(out, Slot::attribute, value.str());
	else if constexpr (std::is_same_v<T, Flag>) {
		if (value.on) out += value.name;
	}
	else if constexpr (std::is_arithmetic_v<T>) out += std::to_string(value);
	else append_text(out, slot, value);
}

}

//html() の第 1 引数。文字列リテラルから、コンパイル時にだけ作れる
template <class... Values>
struct Template {
	template <std::size_t Size>
	consteval Template(const char (&text)[Size]) : source(text, Size - 1) {
		if (const char* wrong = detail::Reader<sizeof...(Values)>(source, places).read()) throw wrong;
		std::size_t at = 0;
		if (!(detail::fits<Values>(places[at++].slot) && ...)) throw "a value of this type may not stand here";
	}
	std::string_view source;
	std::array<detail::Place, sizeof...(Values)> places{};
};

//本文と属性には、文字列 (std::string_view にできるもの) と数値。本文には Html も入る。真偽値は Flag で書く
template <class... Values>
Html html(Template<std::type_identity_t<Values>...> source, const Values&... values) {
	Html made;
	std::size_t from = 0;
	std::size_t index = 0;
	const auto next = [&](const auto& value) {
		const auto [at, slot] = source.places[index++];
		made.text_ += source.source.substr(from, at - from);
		detail::append(made.text_, slot, value);
		from = at + 2;
	};
	(next(values), ...);
	made.text_ += source.source.substr(from);
	return made;
}

}
