// Domain: foundation-runtime
#include "portus/json.hpp"
#include "json_key_order.hpp"
#include "json_number.hpp"
#include "json_wtf8.hpp"

//JSON.stringify と同じ形の出力。Node 版から移したサービスの応答・保存する JSON 文字列を同じバイト列にする
namespace portus {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";
constexpr unsigned char kFirstUnescaped = 0x20;	//これ未満は制御文字としてエスケープする
constexpr std::size_t kWtf8SurrogateBytes = 3;

//s[at] から始まる WTF-8 のサロゲート (符号単位 unit) を出し、読んだバイト数を返す
//  JS の文字列と同じく、高位の直後に低位があれば 1 文字の対として UTF-8 で出す。単独なら JSON.stringify と同じ小文字の u 形式
std::size_t append_surrogate(std::string_view s, std::size_t at, std::uint32_t unit, std::string& out) {
	if (detail::is_high_surrogate(unit)) {
		const std::uint32_t low = detail::wtf8_surrogate_at(s, at + kWtf8SurrogateBytes);
		if (detail::is_low_surrogate(low)) {
			detail::append_utf8(out, detail::combine_surrogates(unit, low));
			return 2 * kWtf8SurrogateBytes;
		}
	}
	out += "\\u";
	for (int shift = 12; shift >= 0; shift -= 4) out.push_back(kHexDigits[(unit >> shift) & 0x0F]);
	return kWtf8SurrogateBytes;
}

void append_quoted(std::string_view s, std::string& out) {
	out.push_back('"');
	for (std::size_t i = 0; i < s.size(); ++i) {
		const char ch = s[i];
		const unsigned char c = static_cast<unsigned char>(ch);
		if (const std::uint32_t unit = detail::wtf8_surrogate_at(s, i)) {
			i += append_surrogate(s, i, unit, out) - 1;
			continue;
		}
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < kFirstUnescaped) {
				out += "\\u00";
				out.push_back(kHexDigits[c >> 4]);
				out.push_back(kHexDigits[c & 0x0F]);
			} else {
				out.push_back(ch);	//0x7F と非 ASCII はそのまま (JSON.stringify と同じ)。サロゲート以外の不正な UTF-8 もそのまま
			}
		}
	}
	out.push_back('"');
}

void append_value(const Json& j, std::string& out);

void append_member(const Json::Member& m, bool first, std::string& out) {
	if (!first) out.push_back(',');
	append_quoted(m.first, out);
	out.push_back(':');
	append_value(m.second, out);
}

void append_object(const Json::Object& members, std::string& out) {
	out.push_back('{');
	if (!detail::has_array_index_key(members)) {
		//よくある形 (添字の形のキーが無い) は並べ替えの表を作らない
		for (std::size_t i = 0; i < members.size(); ++i) append_member(members[i], i == 0, out);
	} else {
		const std::vector<std::size_t> order = detail::js_key_order(members);
		for (std::size_t i = 0; i < order.size(); ++i) append_member(members[order[i]], i == 0, out);
	}
	out.push_back('}');
}

void append_array(const Json::Array& items, std::string& out) {
	out.push_back('[');
	for (std::size_t i = 0; i < items.size(); ++i) {
		if (i != 0) out.push_back(',');
		append_value(items[i], out);
	}
	out.push_back(']');
}

void append_value(const Json& j, std::string& out) {
	if (j.is_null()) out += "null";
	else if (j.is_bool()) out += j.as_bool() ? "true" : "false";
	else if (j.is_number()) detail::append_js_number(j.as_number(), out);
	else if (j.is_string()) append_quoted(j.as_string(), out);
	else if (j.is_array()) append_array(j.items(), out);
	else append_object(j.members(), out);
}

}

std::string json_quote(std::string_view s) {
	std::string out;
	out.reserve(s.size() + 2);
	append_quoted(s, out);
	return out;
}

std::string Json::dump() const {
	std::string out;
	append_value(*this, out);
	return out;
}

}
