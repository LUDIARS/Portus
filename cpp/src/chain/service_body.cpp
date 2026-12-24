// Domain: service-chain
#include "portus/service_frame.hpp"

#include <lorica/checked_integer.hpp>

#include "portus/util.hpp"
#include "service_bytes.hpp"

namespace portus {

using service_detail::put_big_endian;
using service_detail::reader_of;

namespace {

constexpr std::size_t kMaxErrorMessageBytes = 1024;
constexpr std::string_view kEmptyCborArray = "\x80";

//u16 の長さと、その後ろの bytes 列。body の中を指す
std::optional<std::string_view> take_prefixed(lorica::byte_reader& reader, std::string_view body) {
	const auto size = reader.read_big_endian<std::uint16_t>();
	if (!size) return std::nullopt;
	const std::size_t start = reader.offset();
	if (!reader.skip(*size)) return std::nullopt;
	return body.substr(start, *size);
}

//UTF-8 の文字の途中で切らない
std::string_view truncate_text(std::string_view text, std::size_t most) {
	if (text.size() <= most) return text;
	std::size_t end = most;
	while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
	return text.substr(0, end);
}

}

std::optional<ServiceRequestView> decode_service_request(std::string_view body) noexcept {
	auto reader = reader_of(body);
	const auto operation = reader.read_big_endian<std::uint16_t>();
	const auto version = reader.read_big_endian<std::uint16_t>();
	if (!operation || !version) return std::nullopt;
	const auto service_auth = take_prefixed(reader, body);
	if (!service_auth) return std::nullopt;
	const auto subject_auth = take_prefixed(reader, body);
	if (!subject_auth) return std::nullopt;
	return ServiceRequestView{ *operation, *version, *service_auth, *subject_auth, body.substr(reader.offset()) };
}

std::optional<std::string> encode_service_request(const ServiceRequestView& request) {
	const auto service_size = lorica::narrow<std::uint16_t>(request.service_auth.size());
	const auto subject_size = lorica::narrow<std::uint16_t>(request.subject_auth.size());
	if (!service_size || !subject_size) return std::nullopt;
	std::string out;
	out.reserve(8 + request.service_auth.size() + request.subject_auth.size() + request.params.size());
	put_big_endian(out, request.operation);
	put_big_endian(out, request.contract_version);
	put_big_endian(out, *service_size);
	out.append(request.service_auth);
	put_big_endian(out, *subject_size);
	out.append(request.subject_auth);
	out.append(request.params);
	return out;
}

std::optional<ServiceErrorView> decode_service_error(std::string_view body) noexcept {
	auto reader = reader_of(body);
	const auto code = reader.read_big_endian<std::uint16_t>();
	const auto flags = reader.read_big_endian<std::uint8_t>();
	if (!code || !flags) return std::nullopt;
	const auto message = take_prefixed(reader, body);
	if (!message || !utf8_valid(*message)) return std::nullopt;
	return ServiceErrorView{ *code, (*flags & 1) != 0, *message, body.substr(reader.offset()) };
}

std::string encode_service_error(const ServiceErrorView& error) {
	const std::string_view message = utf8_valid(error.message) ? truncate_text(error.message, kMaxErrorMessageBytes) : std::string_view();
	const std::string_view diagnostics = error.diagnostics.empty() ? kEmptyCborArray : error.diagnostics;
	std::string out;
	put_big_endian(out, error.code);
	put_big_endian(out, static_cast<std::uint8_t>(error.retryable ? 1 : 0));
	put_big_endian(out, static_cast<std::uint16_t>(message.size()));
	out.append(message);
	out.append(diagnostics);
	return out;
}

}
