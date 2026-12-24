// Domain: foundation-runtime
#include "portus/crypto.hpp"

namespace portus {

std::string hex(std::string_view data) {
	static const char* digits = "0123456789abcdef";
	std::string out;
	out.reserve(data.size() * 2);
	for (const char ch : data) {
		const unsigned char c = static_cast<unsigned char>(ch);
		out.push_back(digits[c >> 4]);
		out.push_back(digits[c & 0x0F]);
	}
	return out;
}

static std::string encode(std::string_view data, const char* table, bool pad) {
	std::string out;
	out.reserve((data.size() + 2) / 3 * 4);
	std::size_t i = 0;
	for (; i + 2 < data.size(); i += 3) {
		const unsigned v = (static_cast<unsigned char>(data[i]) << 16) | (static_cast<unsigned char>(data[i + 1]) << 8) | static_cast<unsigned char>(data[i + 2]);
		out.push_back(table[(v >> 18) & 63]);
		out.push_back(table[(v >> 12) & 63]);
		out.push_back(table[(v >> 6) & 63]);
		out.push_back(table[v & 63]);
	}
	const std::size_t rest = data.size() - i;
	if (rest == 1) {
		const unsigned v = static_cast<unsigned char>(data[i]) << 16;
		out.push_back(table[(v >> 18) & 63]);
		out.push_back(table[(v >> 12) & 63]);
		if (pad) out += "==";
	} else if (rest == 2) {
		const unsigned v = (static_cast<unsigned char>(data[i]) << 16) | (static_cast<unsigned char>(data[i + 1]) << 8);
		out.push_back(table[(v >> 18) & 63]);
		out.push_back(table[(v >> 12) & 63]);
		out.push_back(table[(v >> 6) & 63]);
		if (pad) out.push_back('=');
	}
	return out;
}

std::string base64_encode(std::string_view data) {
	return encode(data, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", true);
}

std::string base64url_encode(std::string_view data) {
	return encode(data, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_", false);
}

static int sextet(char c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+' || c == '-') return 62;
	if (c == '/' || c == '_') return 63;
	return -1;
}

bool base64_decode(std::string_view text, std::string& out) {
	out.clear();
	while (!text.empty() && text.back() == '=') text.remove_suffix(1);
	if (text.size() % 4 == 1) return false;

	unsigned acc = 0;
	int bits = 0;
	for (const char c : text) {
		const int v = sextet(c);
		if (v < 0) return false;
		acc = (acc << 6) | static_cast<unsigned>(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back(static_cast<char>((acc >> bits) & 0xFF));
		}
	}
	return true;
}

std::string base64_decode_lenient(std::string_view text) {
	std::string out;
	out.reserve(text.size() / 4 * 3 + 2);
	unsigned acc = 0;
	int count = 0;	//今の 4 文字の組に入った有効文字の数
	for (const char c : text) {
		if (c == '=') break;	//Node は '=' に出会った所で読むのをやめる (後ろに続く文字は見ない)
		const int v = sextet(c);
		if (v < 0) continue;	//不明な文字は読み飛ばす (Node と同じ。拒否はしない)
		acc = (acc << 6) | static_cast<unsigned>(v);
		if (++count == 4) {
			out.push_back(static_cast<char>((acc >> 16) & 0xFF));
			out.push_back(static_cast<char>((acc >> 8) & 0xFF));
			out.push_back(static_cast<char>(acc & 0xFF));
			acc = 0;
			count = 0;
		}
	}
	if (count == 2) {
		out.push_back(static_cast<char>((acc >> 4) & 0xFF));
	} else if (count == 3) {
		out.push_back(static_cast<char>((acc >> 10) & 0xFF));
		out.push_back(static_cast<char>((acc >> 2) & 0xFF));
	}
	return out;
}

//base64url のアルファベットだけの 6 ビット値。標準のアルファベットの '+' '/' は不正
static int url_sextet(char c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '-') return 62;
	if (c == '_') return 63;
	return -1;
}

//端数の文字に余ったビットが立っていれば正規形ではない
static bool decode_url_strict(std::string_view text, std::string& out) {
	if (text.size() % 4 == 1) return false;
	out.reserve(text.size() / 4 * 3 + 2);
	unsigned acc = 0;
	int bits = 0;
	for (const char c : text) {
		const int v = url_sextet(c);
		if (v < 0) return false;
		acc = ((acc << 6) | static_cast<unsigned>(v)) & 0xFFFF;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back(static_cast<char>((acc >> bits) & 0xFF));
		}
	}
	return (acc & ((1u << bits) - 1)) == 0;
}

bool base64url_decode_strict(std::string_view text, std::string& out) {
	out.clear();
	if (decode_url_strict(text, out)) return true;
	out.clear();
	return false;
}

static int hex_digit(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

bool hex_decode(std::string_view text, std::string& out) {
	out.clear();
	if (text.size() % 2 != 0) return false;
	out.reserve(text.size() / 2);
	for (std::size_t i = 0; i < text.size(); i += 2) {
		const int hi = hex_digit(text[i]);
		const int lo = hex_digit(text[i + 1]);
		if (hi < 0 || lo < 0) {
			out.clear();
			return false;
		}
		out.push_back(static_cast<char>((hi << 4) | lo));
	}
	return true;
}

}
