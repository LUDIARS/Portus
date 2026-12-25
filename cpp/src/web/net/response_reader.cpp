// Domain: web-source
#include "portus/web/net/response_reader.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string_view>

#include "portus/util.hpp"

#include "portus/web/net/fetch_error.hpp"

namespace portus::web::net {

namespace {

constexpr std::size_t kReadBytes = 16 * 1024;
constexpr std::size_t kMaxHeadBytes = 64 * 1024;
constexpr std::size_t kMaxLineBytes = 8 * 1024;		//chunk の長さの行と、終わりの見出し
constexpr std::size_t kMaxTrailerLines = 100;

FetchError too_large(std::size_t max_bytes) {
	return FetchError("response too large: more than " + std::to_string(max_bytes) + " bytes");
}

//"1a;ext" → 26
std::size_t chunk_size(std::string_view line) {
	const std::string_view digits = portus::trim(line.substr(0, line.find(';')));
	std::uint32_t size = 0;
	const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), size, 16);
	if (digits.empty() || error != std::errc() || end != digits.data() + digits.size()) throw FetchError("invalid chunk");
	return size;
}

}

bool ResponseReader::fill() {
	buffered_.erase(0, used_);
	used_ = 0;
	const std::size_t before = buffered_.size();
	buffered_.resize(before + kReadBytes);
	const std::size_t received = source_(buffered_.data() + before, kReadBytes);
	buffered_.resize(before + received);
	return received > 0;
}

portus::ResponseHead ResponseReader::read_head() {
	while (true) {
		portus::ResponseHead head;
		std::size_t consumed = 0;
		const auto result = portus::parse_response_head(std::string_view(buffered_).substr(used_), kMaxHeadBytes, head, consumed);
		if (result == portus::ParseResult::Bad) throw FetchError("invalid response");
		if (result == portus::ParseResult::Incomplete) {
			if (!fill()) throw FetchError("socket hang up");
			continue;
		}
		used_ += consumed;
		if (head.status >= 200) return head;
	}
}

std::string ResponseReader::read_body(const portus::ResponseHead& head, const BodyLimit& limit) {
	if (portus::header_has_token(head.headers.get("transfer-encoding"), "chunked")) return read_chunks(limit);
	if (!head.headers.find("content-length")) return read_until_closed(limit);
	std::uint64_t length = 0;
	if (!portus::parse_content_length(head.headers, length)) throw FetchError("invalid response");
	if (length > limit.max_bytes && !limit.is_cut) throw FetchError("response too large: " + std::to_string(length) + " bytes");
	std::string body;
	take(static_cast<std::size_t>(std::min<std::uint64_t>(length, limit.max_bytes)), body);
	return body;
}

void ResponseReader::take(std::size_t count, std::string& out) {
	while (count > 0) {
		if (used_ == buffered_.size() && !fill()) throw FetchError("aborted");
		const std::size_t part = std::min(count, buffered_.size() - used_);
		out.append(buffered_, used_, part);
		used_ += part;
		count -= part;
	}
}

std::string ResponseReader::take_line() {
	while (true) {
		const std::size_t end = buffered_.find("\r\n", used_);
		if (end != std::string::npos) {
			std::string line = buffered_.substr(used_, end - used_);
			used_ = end + 2;
			return line;
		}
		if (buffered_.size() - used_ > kMaxLineBytes) throw FetchError("invalid chunk");
		if (!fill()) throw FetchError("aborted");
	}
}

std::string ResponseReader::read_chunks(const BodyLimit& limit) {
	std::string body;
	while (const std::size_t size = chunk_size(take_line())) {
		const std::size_t room = limit.max_bytes - body.size();
		if (size > room) {
			if (!limit.is_cut) throw too_large(limit.max_bytes);
			take(room, body);
			return body;
		}
		take(size, body);
		if (!take_line().empty()) throw FetchError("invalid chunk");
	}
	for (std::size_t lines = 0; !take_line().empty(); ++lines) {
		if (lines == kMaxTrailerLines) throw FetchError("invalid chunk");
	}
	return body;
}

std::string ResponseReader::read_until_closed(const BodyLimit& limit) {
	std::string body;
	do {
		body.append(buffered_, used_, std::string::npos);
		used_ = buffered_.size();
		if (body.size() > limit.max_bytes) {
			if (!limit.is_cut) throw too_large(limit.max_bytes);
			body.resize(limit.max_bytes);
			return body;
		}
	} while (fill());
	return body;
}

}
