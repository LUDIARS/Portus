// Domain: http-server
#include "multipart_headers.hpp"

#include <cstddef>

namespace portus::detail {

namespace {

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

bool equals_ignore_case(std::string_view a, std::string_view lower) {
	if (a.size() != lower.size()) return false;
	for (std::size_t i = 0; i < a.size(); ++i) {
		char c = a[i];
		if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
		if (c != lower[i]) return false;
	}
	return true;
}

std::string_view skip_leading_space_tab(std::string_view s) {
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
	return s;
}

std::string_view trim_trailing_space_tab(std::string_view s) {
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
	return s;
}

bool starts_at(std::string_view s, std::size_t pos, std::string_view what) {
	return pos <= s.size() && s.size() - pos >= what.size() && s.compare(pos, what.size(), what) == 0;
}

//pos は開きの '"' の次。中身は次の '"' まで (WHATWG と同じく '\' による逃がしは無い)。閉じの '"' の次へ進める
bool take_quoted(std::string_view s, std::size_t& pos, std::string_view& value) {
	const std::size_t close = s.find('"', pos);
	if (close == std::string_view::npos) return false;
	value = s.substr(pos, close - pos);
	pos = close + 1;
	return true;
}

constexpr std::string_view kDispositionPrefix = "form-data; name=\"";
constexpr std::string_view kFilenamePrefix = "; filename=\"";

//undici (WHATWG の multipart/form-data の解析の草案) と同じく、値は `form-data; name="` で始まり (大小・空白も固定)、
//  name の閉じの '"' の直後に続けてよいのは `; filename="..."` だけ。行に何か残れば失敗 (他の属性・末尾の空白・token の値も不可)
bool parse_disposition(std::string_view value, MultipartPartHeaders& out) {
	if (!starts_at(value, 0, kDispositionPrefix)) return false;
	std::size_t pos = kDispositionPrefix.size();
	if (!take_quoted(value, pos, out.name)) return false;
	out.filename = std::string_view();
	out.has_filename = false;
	if (starts_at(value, pos, kFilenamePrefix)) {
		pos += kFilenamePrefix.size();
		if (!take_quoted(value, pos, out.filename)) return false;
		out.has_filename = true;
	}
	return pos == value.size();
}

int hex_value(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

}

MultipartStatus parse_part_headers(std::string_view block, MultipartPartHeaders& out) {
	out = MultipartPartHeaders();
	bool has_name = false;
	bool base64 = false;
	while (!block.empty()) {
		const std::size_t eol = block.find("\r\n");
		if (eol == std::string_view::npos) return MultipartStatus::malformed;
		const std::string_view line = block.substr(0, eol);
		block.remove_prefix(eol + 2);
		if (line.find_first_of("\r\n") != std::string_view::npos) return MultipartStatus::malformed;

		const std::size_t colon = line.find(':');
		if (colon == std::string_view::npos) return MultipartStatus::malformed;
		const std::string_view name = trim_trailing_space_tab(skip_leading_space_tab(line.substr(0, colon)));
		if (!is_token(name)) return MultipartStatus::malformed;
		//':' の後の空白とタブは読み飛ばす。末尾の空白は Content-Type などでは除き、Content-Disposition では残す (undici と同じく失敗になる)
		const std::string_view value = skip_leading_space_tab(line.substr(colon + 1));

		if (equals_ignore_case(name, "content-disposition")) {
			if (!parse_disposition(value, out)) return MultipartStatus::malformed;
			has_name = true;
		} else if (equals_ignore_case(name, "content-type")) {
			out.content_type = trim_trailing_space_tab(value);
			out.has_content_type = true;
		} else if (equals_ignore_case(name, "content-transfer-encoding")) {
			//undici が復号するのは値がちょうど "base64" のときだけで、他の値は本文のまま使う。同じヘッダが並べば後のものが効く
			base64 = trim_trailing_space_tab(value) == "base64";
		}
	}
	if (!has_name || base64) return MultipartStatus::malformed;
	return MultipartStatus::ok;
}

std::string decode_disposition_value(std::string_view raw) {
	std::string out;
	out.reserve(raw.size());
	for (std::size_t i = 0; i < raw.size(); ++i) {
		if (raw[i] == '%' && i + 2 < raw.size()) {
			const int hi = hex_value(raw[i + 1]);
			const int lo = hex_value(raw[i + 2]);
			const int code = hi < 0 || lo < 0 ? -1 : (hi << 4) | lo;
			if (code == 0x0A || code == 0x0D || code == 0x22) {
				out.push_back(static_cast<char>(code));
				i += 2;
				continue;
			}
		}
		out.push_back(raw[i]);
	}
	return out;
}

}
