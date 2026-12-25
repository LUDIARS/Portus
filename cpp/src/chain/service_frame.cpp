// Domain: service-chain
#include "portus/service_frame.hpp"

#include <lorica/checked_integer.hpp>

#include "service_bytes.hpp"

namespace portus {

using service_detail::put_big_endian;
using service_detail::reader_of;

static std::optional<ServiceFrameKind> known_kind(std::uint8_t kind) {
	if (kind < static_cast<std::uint8_t>(ServiceFrameKind::request) || kind > static_cast<std::uint8_t>(ServiceFrameKind::push)) return std::nullopt;
	return static_cast<ServiceFrameKind>(kind);
}

ServiceFrameSide service_frame_side(ServiceFrameKind kind) {
	switch (kind) {
	case ServiceFrameKind::request: return ServiceFrameSide::callee;
	case ServiceFrameKind::response:
	case ServiceFrameKind::error:
	case ServiceFrameKind::push: return ServiceFrameSide::caller;
	case ServiceFrameKind::ping:
	case ServiceFrameKind::pong: break;
	}
	return ServiceFrameSide::link;
}

std::optional<std::string> encode_service_frame(ServiceFrameKind kind, std::uint32_t request_id, std::string_view body) {
	const auto length = lorica::checked_add(body.size(), kServiceFrameMinLength);
	const auto field = length ? lorica::narrow<std::uint32_t>(*length) : std::nullopt;
	if (!field) return std::nullopt;
	std::string out;
	out.reserve(kServiceFrameHeaderBytes + body.size());
	put_big_endian(out, *field);
	put_big_endian(out, static_cast<std::uint8_t>(kind));
	put_big_endian(out, request_id);
	out.append(body);
	return out;
}

void ServiceFrameReader::append(std::string_view chunk) noexcept {
	if (failed_) return;
	//取り出し済みの分を詰めてから足す
	if (position_ > 0) {
		buffer_.erase(0, position_);
		position_ = 0;
	}
	buffer_.append(chunk);
}

std::optional<ServiceFrame> ServiceFrameReader::next() noexcept {
	if (failed_) return std::nullopt;
	const std::string_view rest = std::string_view(buffer_).substr(position_);
	auto reader = reader_of(rest);
	const auto length = reader.read_big_endian<std::uint32_t>();
	if (!length) return std::nullopt;
	if (*length < kServiceFrameMinLength || *length > max_length_) {
		failed_ = true;
		return std::nullopt;
	}
	const auto kind_field = reader.read_big_endian<std::uint8_t>();
	if (!kind_field) return std::nullopt;
	const auto kind = known_kind(*kind_field);
	if (!kind) {
		failed_ = true;
		return std::nullopt;
	}
	const auto request_id = reader.read_big_endian<std::uint32_t>();
	const std::size_t body_size = *length - kServiceFrameMinLength;
	if (!request_id || reader.remaining() < body_size) return std::nullopt;
	ServiceFrame frame{ *kind, *request_id, std::string(rest.substr(reader.offset(), body_size)) };
	position_ += kServiceFrameHeaderBytes + body_size;
	return frame;
}

}
