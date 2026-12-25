// Domain: web-source
#include "web/xml/attributes.hpp"

#include <cstddef>

#include "portus/text.hpp"

#include "portus/web/text/utf8.hpp"

namespace portus::web::xml {

namespace {

//"media:url" → "url"。xmlns の宣言は空
std::string local_name(std::string_view name) {
	const std::size_t colon = name.find(':');
	if (name.substr(0, colon) == "xmlns") return "";
	if (colon == std::string_view::npos || name.find(':', colon + 1) != std::string_view::npos) return std::string(name);
	return (name.front() == '/' ? "/" : "") + std::string(name.substr(colon + 1));
}

std::size_t after_spaces(std::string_view text, std::size_t at) {
	while (const std::size_t space = js::whitespace_at(text, at)) at += space;
	return at;
}

}

void read_attributes(std::string_view text, Node& node) {
	//閉じない引用符を、属性ごとに終わりまで探し直さない
	bool may_have_double = true;
	bool may_have_single = true;
	for (std::size_t at = 0; at < text.size();) {
		const std::size_t start = at;
		while (at < text.size() && text[at] != '=' && js::whitespace_at(text, at) == 0) at += js::char_at(text, at).bytes;
		if (at == start) {
			at += text[at] == '=' ? 1 : js::whitespace_at(text, at);
			continue;
		}
		const std::string_view name = text.substr(start, at - start);
		at = after_spaces(text, at);
		if (at >= text.size() || text[at] != '=') continue;
		const std::size_t open = after_spaces(text, at + 1);
		if (open >= text.size() || (text[open] != '"' && text[open] != '\'')) continue;
		bool& may_close = text[open] == '"' ? may_have_double : may_have_single;
		const std::size_t close = may_close ? text.find(text[open], open + 1) : std::string_view::npos;
		if (close == std::string_view::npos) {
			may_close = false;
			continue;
		}
		at = close + 1;
		if (const std::string key = local_name(name); !key.empty()) node.set_attribute(key, std::string(portus::ecma_trim(text.substr(open + 1, close - open - 1))));
	}
}

}
