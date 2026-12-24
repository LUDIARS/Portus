// Domain: http-server
#include "multipart_type.hpp"

#include <cstddef>

#include "portus/util.hpp"

namespace portus::detail {

namespace {

constexpr std::size_t kMaxBoundaryBytes = 70;	//RFC 2046 §5.1.1

bool is_http_whitespace(char c) {
	return c == '\t' || c == '\n' || c == '\r' || c == ' ';
}

bool is_token_char(char ch) {
	const unsigned char c = static_cast<unsigned char>(ch);
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
		|| c == '!' || c == '#' || c == '$' || c == '%' || c == '&' || c == '\'' || c == '*' || c == '+'
		|| c == '-' || c == '.' || c == '^' || c == '_' || c == '`' || c == '|' || c == '~';
}

bool is_token(std::string_view s) {
	if (s.empty()) return false;
	for (const char c : s) {
		if (!is_token_char(c)) return false;
	}
	return true;
}

//WHATWG の HTTP quoted-string token code point (タブ、0x20〜0x7E、0x80〜0xFF)
bool is_quoted_token(std::string_view s) {
	for (const char ch : s) {
		const unsigned char c = static_cast<unsigned char>(ch);
		if (!(c == '\t' || (c >= 0x20 && c <= 0x7E) || c >= 0x80)) return false;
	}
	return true;
}

//RFC 2046 の bchars (DIGIT / ALPHA / ' ( ) + _ , - . / : = ? 空白)。末尾の空白は不可
bool is_valid_boundary(std::string_view b) {
	if (b.empty() || b.size() > kMaxBoundaryBytes || b.back() == ' ') return false;
	for (const char ch : b) {
		const unsigned char c = static_cast<unsigned char>(ch);
		const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
			|| c == '\'' || c == '(' || c == ')' || c == '+' || c == '_' || c == ',' || c == '-'
			|| c == '.' || c == '/' || c == ':' || c == '=' || c == '?' || c == ' ';
		if (!ok) return false;
	}
	return true;
}

std::string_view trim_http_whitespace(std::string_view s) {
	while (!s.empty() && is_http_whitespace(s.front())) s.remove_prefix(1);
	while (!s.empty() && is_http_whitespace(s.back())) s.remove_suffix(1);
	return s;
}

//WHATWG の "collect an HTTP quoted string" (extract-value)。pos は開きの '"' を指す
std::string collect_quoted_string(std::string_view s, std::size_t& pos) {
	std::string value;
	++pos;
	while (pos < s.size()) {
		const std::size_t stop = s.find_first_of("\"\\", pos);
		const std::size_t end = stop == std::string_view::npos ? s.size() : stop;
		value.append(s.data() + pos, end - pos);
		pos = end;
		if (pos >= s.size()) break;
		const char quote_or_backslash = s[pos++];
		if (quote_or_backslash == '"') break;
		if (pos >= s.size()) {
			value.push_back('\\');
			break;
		}
		value.push_back(s[pos++]);
	}
	return value;
}

std::size_t find_or_end(std::string_view s, char c, std::size_t from) {
	const std::size_t at = s.find(c, from);
	return at == std::string_view::npos ? s.size() : at;
}

}

MultipartStatus multipart_boundary(std::string_view content_type, std::string& boundary) {
	const std::string_view s = trim_http_whitespace(content_type);
	const std::size_t slash = s.find('/');
	if (slash == std::string_view::npos || !is_token(s.substr(0, slash))) return MultipartStatus::not_multipart;
	std::size_t pos = find_or_end(s, ';', slash + 1);
	std::string_view subtype = s.substr(slash + 1, pos - slash - 1);
	while (!subtype.empty() && is_http_whitespace(subtype.back())) subtype.remove_suffix(1);
	if (!is_token(subtype)) return MultipartStatus::not_multipart;
	if (to_lower(s.substr(0, slash)) != "multipart" || to_lower(subtype) != "form-data") return MultipartStatus::not_multipart;

	bool found = false;
	while (pos < s.size()) {
		++pos;	//';' を飛ばす
		while (pos < s.size() && is_http_whitespace(s[pos])) ++pos;
		const std::size_t name_end = s.find_first_of(";=", pos);
		const std::size_t name_stop = name_end == std::string_view::npos ? s.size() : name_end;
		const std::string name = to_lower(s.substr(pos, name_stop - pos));
		pos = name_stop;
		if (pos < s.size()) {
			if (s[pos] == ';') continue;
			++pos;	//'=' を飛ばす
		}
		if (pos >= s.size()) break;

		std::string value;
		if (s[pos] == '"') {
			value = collect_quoted_string(s, pos);
			pos = find_or_end(s, ';', pos);
		} else {
			const std::size_t value_end = find_or_end(s, ';', pos);
			std::string_view raw = s.substr(pos, value_end - pos);
			pos = value_end;
			while (!raw.empty() && is_http_whitespace(raw.back())) raw.remove_suffix(1);
			if (raw.empty()) continue;
			value.assign(raw.data(), raw.size());
		}
		//同じ名前は最初の有効なものを使う (WHATWG)
		if (name == "boundary" && !found && is_quoted_token(value)) {
			boundary = std::move(value);
			found = true;
		}
	}
	if (!found || !is_valid_boundary(boundary)) return MultipartStatus::invalid_boundary;
	return MultipartStatus::ok;
}

}
