// Domain: foundation-runtime
#include "portus/markup.hpp"

#include <algorithm>
#include <utility>

#include "portus/util.hpp"

namespace portus::markup {

Link::Link(std::string address) : address_(std::move(address)) {
	const auto lower = to_lower(address_);
	const bool local = lower.starts_with('/') && !lower.starts_with("//") && !lower.starts_with("/\\");
	const bool web = lower.starts_with("https://") || lower.starts_with("http://");
	const bool clean = std::none_of(address_.begin(), address_.end(), [](unsigned char c) { return c <= 0x20 || c == 0x7f; });
	if (!clean || (!local && !web)) address_ = "#";
}

namespace detail {

void append_text(std::string& out, Slot slot, std::string_view text) {
	std::string encoded;
	if (slot == Slot::part) {
		encoded = percent_encode_component(text);
		text = encoded;
	}
	for (const char c : text) {
		switch (c) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		case '\'': out += "&#39;"; break;
		default: out += c;
		}
	}
}

}

}
