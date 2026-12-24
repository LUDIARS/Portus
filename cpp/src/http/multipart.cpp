// Domain: http-server
//multipart/form-data の本文を区切りで部分に分け、上限と予算を確かめながら欄とファイルの範囲を集める
#include "portus/http_multipart.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include <lorica/byte_view.hpp>
#include <lorica/checked_size.hpp>

#include "multipart_headers.hpp"
#include "multipart_type.hpp"

namespace portus {

namespace {

constexpr std::string_view kCrlf = "\r\n";
constexpr std::string_view kDashes = "--";

//1 部分の確保回数の見積もり。文字欄は名前・値・表の節、ファイルは表のキー・name・filename・content_type・表の節
constexpr std::size_t kFieldAllocations = 3;
constexpr std::size_t kFileAllocations = 5;

bool has_at(std::string_view s, std::size_t pos, std::string_view what) {
	return pos <= s.size() && s.size() - pos >= what.size() && s.compare(pos, what.size(), what) == 0;
}

//File.type の正規化: U+0020〜U+007E 以外を含めば空、他は小文字
std::string normalize_file_type(const detail::MultipartPartHeaders& headers) {
	if (!headers.has_content_type) return "text/plain";
	std::string out;
	out.reserve(headers.content_type.size());
	for (const char ch : headers.content_type) {
		const unsigned char c = static_cast<unsigned char>(ch);
		if (c < 0x20 || c > 0x7E) return std::string();
		out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : ch);
	}
	return out;
}

//本文を前から 1 度だけ読む。部分の中身は CRLF + "--" + boundary の手前まで
class MultipartReader {
public:
	MultipartReader(std::string_view body, const std::string& boundary, const MultipartLimits& limits, lorica::input_budget& budget)
		: body_(body), delimiter_(std::string(kCrlf) + std::string(kDashes) + boundary), limits_(limits), budget_(budget) {}
	MultipartReader(const MultipartReader&) = delete;
	MultipartReader& operator=(const MultipartReader&) = delete;

	MultipartStatus read(MultipartForm& form) {
		//undici と同じく、最初の区切りの前に置けるのは CRLF だけ (前置き preamble は受けない)
		const std::string_view dash_boundary = std::string_view(delimiter_).substr(kCrlf.size());
		std::size_t pos = skip_crlfs(0);
		if (!has_at(body_, pos, dash_boundary)) return MultipartStatus::malformed;
		std::size_t parts = 0;
		for (;;) {
			pos += dash_boundary.size();
			//閉じの区切り。後ろに置けるのも CRLF だけ (後置き epilogue は受けない)
			if (has_at(body_, pos, kDashes)) {
				return skip_crlfs(pos + kDashes.size()) == body_.size() ? MultipartStatus::ok : MultipartStatus::malformed;
			}
			if (!has_at(body_, pos, kCrlf)) return MultipartStatus::malformed;
			pos += kCrlf.size();
			if (++parts > limits_.max_parts) return MultipartStatus::too_many_parts;
			const MultipartStatus status = read_part(pos, form);
			if (status != MultipartStatus::ok) return status;
		}
	}

private:
	//pos から CRLF の並びを読み飛ばした位置
	std::size_t skip_crlfs(std::size_t pos) const {
		while (has_at(body_, pos, kCrlf)) pos += kCrlf.size();
		return pos;
	}

	//CRLF + "--" + boundary を from から探す。区切りは CR で始まり、2 バイト目以降に CR を含まない (bchars に CR は無い)。
	//  CR の位置だけを候補にし、一致した分は次の候補になり得ないので飛ばす。本文の長さに比例する手間で終わる
	//  (boundary を相手が決めても、Boyer–Moore–Horspool のような 本文長 × 区切り長 の最悪にならない)
	std::size_t find_delimiter(std::size_t from) const {
		while (from < body_.size()) {
			const std::size_t cr = body_.find('\r', from);
			if (cr == std::string_view::npos) return std::string_view::npos;
			std::size_t matched = 1;
			while (matched < delimiter_.size() && cr + matched < body_.size() && body_[cr + matched] == delimiter_[matched]) ++matched;
			if (matched == delimiter_.size()) return cr;
			from = cr + matched;
		}
		return std::string_view::npos;
	}

	//pos は部分のヘッダ部の先頭。読み終えたら次の "--" + boundary の先頭へ進める
	MultipartStatus read_part(std::size_t& pos, MultipartForm& form) {
		std::size_t content_start = 0;
		std::string_view block;
		const MultipartStatus head = header_block(pos, block, content_start);
		if (head != MultipartStatus::ok) return head;
		detail::MultipartPartHeaders headers;
		const MultipartStatus parsed = detail::parse_part_headers(block, headers);
		if (parsed != MultipartStatus::ok) return parsed;

		const std::size_t end = find_delimiter(content_start);
		if (end == std::string_view::npos) return MultipartStatus::malformed;
		const std::size_t length = end - content_start;
		pos = end + kCrlf.size();
		if (!lorica::contains_range(body_.size(), content_start, length)) return MultipartStatus::malformed;
		return headers.has_filename ? store_file(headers, content_start, length, form) : store_field(headers, content_start, length, form);
	}

	//ヘッダ部 (区切りの空行まで) を max_part_header_bytes の内側で探す
	MultipartStatus header_block(std::size_t pos, std::string_view& block, std::size_t& content_start) const {
		if (has_at(body_, pos, kCrlf)) {
			block = std::string_view();
			content_start = pos + kCrlf.size();
			return MultipartStatus::ok;
		}
		const std::size_t remaining = body_.size() - pos;
		const std::string_view window = body_.substr(pos, std::min(remaining, limits_.max_part_header_bytes));
		const std::size_t blank = window.find("\r\n\r\n");
		if (blank == std::string_view::npos) {
			return remaining > limits_.max_part_header_bytes ? MultipartStatus::header_too_large : MultipartStatus::malformed;
		}
		block = window.substr(0, blank + kCrlf.size());
		content_start = pos + blank + 2 * kCrlf.size();
		return MultipartStatus::ok;
	}

	MultipartStatus store_field(const detail::MultipartPartHeaders& headers, std::size_t offset, std::size_t length, MultipartForm& form) {
		if (length > limits_.max_field_bytes) return MultipartStatus::field_too_large;
		const auto bytes = lorica::checked_add(headers.name.size(), length);
		if (!bytes || !budget_.consume(*bytes, 1, kFieldAllocations)) return MultipartStatus::budget_exhausted;
		std::string name = detail::decode_disposition_value(headers.name);
		form.files.erase(name);
		form.fields[std::move(name)] = std::string(body_.substr(offset, length));
		return MultipartStatus::ok;
	}

	MultipartStatus store_file(const detail::MultipartPartHeaders& headers, std::size_t offset, std::size_t length, MultipartForm& form) {
		if (length > limits_.max_file_bytes) return MultipartStatus::file_too_large;
		//content_type は正規化で長くならない ("text/plain" の既定値を含めて見積もる)
		const std::size_t type_bytes = std::max(headers.content_type.size(), std::string_view("text/plain").size());
		const auto names = lorica::checked_multiply(headers.name.size(), std::size_t{2});
		const auto with_filename = names ? lorica::checked_add(*names, headers.filename.size()) : std::nullopt;
		const auto bytes = with_filename ? lorica::checked_add(*with_filename, type_bytes) : std::nullopt;
		if (!bytes || !budget_.consume(*bytes, 1, kFileAllocations)) return MultipartStatus::budget_exhausted;

		MultipartFile file;
		file.name = detail::decode_disposition_value(headers.name);
		file.filename = detail::decode_disposition_value(headers.filename);
		file.content_type = normalize_file_type(headers);
		file.offset = offset;
		file.length = length;
		form.fields.erase(file.name);
		std::string key = file.name;
		form.files[std::move(key)] = std::move(file);
		return MultipartStatus::ok;
	}

	std::string_view body_;
	const std::string delimiter_;	//CRLF + "--" + boundary
	const MultipartLimits& limits_;
	lorica::input_budget& budget_;
};

}

MultipartResult parse_multipart_form_data(std::string_view content_type, std::string_view body,
	const MultipartLimits& limits, lorica::input_budget& budget) {
	MultipartResult result;
	std::string boundary;
	result.status = detail::multipart_boundary(content_type, boundary);
	if (result.status != MultipartStatus::ok) return result;
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): 同じバイト列を std::byte で見る (§C2.5)
	if (!lorica::byte_view::make(reinterpret_cast<const std::byte*>(body.data()), body.size(), limits.max_body_bytes)) {
		result.status = MultipartStatus::body_too_large;
		return result;
	}
	MultipartReader reader(body, boundary, limits, budget);
	result.status = reader.read(result.form);
	if (result.status != MultipartStatus::ok) result.form = MultipartForm();
	return result;
}

}
