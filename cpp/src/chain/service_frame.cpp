// Domain: service-chain
#include "portus/service_frame.hpp"

#include <array>
#include <cstring>

#include <lorica/checked_integer.hpp>

#include "service_bytes.hpp"

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#include <nmmintrin.h>
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <nmmintrin.h>
#elif defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif

namespace portus {

using service_detail::put_big_endian;
using service_detail::reader_of;

namespace {

constexpr std::uint8_t kCrc8AutosarPoly = 0x2F;
constexpr std::uint8_t kCrc8AutosarInit = 0xFF;
constexpr std::uint8_t kCrc8AutosarXorOut = 0xFF;
constexpr std::uint32_t kCrc32cReflectedPoly = 0x82F63B78u;

constexpr std::array<std::array<std::uint8_t, 256>, 8> make_crc8_tables() noexcept {
	std::array<std::array<std::uint8_t, 256>, 8> tables{};
	for (std::size_t i = 0; i < 256; ++i) {
		std::uint8_t crc = static_cast<std::uint8_t>(i);
		for (int bit = 0; bit < 8; ++bit) {
			if ((crc & 0x80u) != 0) crc = static_cast<std::uint8_t>((crc << 1) ^ kCrc8AutosarPoly);
			else crc = static_cast<std::uint8_t>(crc << 1);
		}
		tables[0][i] = crc;
	}
	for (std::size_t t = 1; t < 8; ++t) {
		for (std::size_t i = 0; i < 256; ++i) {
			tables[t][i] = tables[0][tables[t - 1][i]];
		}
	}
	return tables;
}

constexpr std::array<std::array<std::uint32_t, 256>, 4> make_crc32c_tables() noexcept {
	std::array<std::array<std::uint32_t, 256>, 4> tables{};
	for (std::size_t i = 0; i < 256; ++i) {
		std::uint32_t crc = static_cast<std::uint32_t>(i);
		for (int bit = 0; bit < 8; ++bit) {
			if ((crc & 1u) != 0) crc = (crc >> 1) ^ kCrc32cReflectedPoly;
			else crc >>= 1;
		}
		tables[0][i] = crc;
	}
	for (std::size_t t = 1; t < 4; ++t) {
		for (std::size_t i = 0; i < 256; ++i) {
			const std::uint32_t prev = tables[t - 1][i];
			tables[t][i] = (prev >> 8) ^ tables[0][prev & 0xFFu];
		}
	}
	return tables;
}

constexpr auto kCrc8Tables = make_crc8_tables();
constexpr auto kCrc32cTables = make_crc32c_tables();

std::uint32_t crc32c_sw(std::uint32_t crc, const std::uint8_t* ptr, std::size_t len) noexcept {
	while (len >= 4) {
		std::uint32_t word = 0;
		std::memcpy(&word, ptr, sizeof(word));
		crc ^= word;
		crc = kCrc32cTables[3][crc & 0xFFu] ^
			kCrc32cTables[2][(crc >> 8) & 0xFFu] ^
			kCrc32cTables[1][(crc >> 16) & 0xFFu] ^
			kCrc32cTables[0][(crc >> 24) & 0xFFu];
		ptr += 4;
		len -= 4;
	}
	while (len-- > 0) {
		crc = (crc >> 8) ^ kCrc32cTables[0][(crc ^ *ptr++) & 0xFFu];
	}
	return crc;
}

#if (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
__attribute__((target("sse4.2")))
std::uint32_t crc32c_hw_x64(std::uint32_t crc, const std::uint8_t* ptr, std::size_t len) noexcept {
	std::uint64_t acc = crc;
	while (len >= 8) {
		std::uint64_t word = 0;
		std::memcpy(&word, ptr, sizeof(word));
		acc = _mm_crc32_u64(acc, word);
		ptr += 8;
		len -= 8;
	}
	std::uint32_t out = static_cast<std::uint32_t>(acc);
	while (len-- > 0) out = _mm_crc32_u8(out, *ptr++);
	return out;
}

bool cpu_has_sse42() noexcept {
	static const bool supported = [] {
		__builtin_cpu_init();
		return __builtin_cpu_supports("sse4.2") != 0;
	}();
	return supported;
}
#elif defined(_MSC_VER) && defined(_M_X64)
std::uint32_t crc32c_hw_x64(std::uint32_t crc, const std::uint8_t* ptr, std::size_t len) noexcept {
	std::uint64_t acc = crc;
	while (len >= 8) {
		std::uint64_t word = 0;
		std::memcpy(&word, ptr, sizeof(word));
		acc = _mm_crc32_u64(acc, word);
		ptr += 8;
		len -= 8;
	}
	std::uint32_t out = static_cast<std::uint32_t>(acc);
	while (len-- > 0) out = _mm_crc32_u8(out, *ptr++);
	return out;
}

bool cpu_has_sse42() noexcept {
	static const bool supported = [] {
		int regs[4] = {};
		__cpuid(regs, 1);
		return (regs[2] & (1 << 20)) != 0;
	}();
	return supported;
}
#endif

constexpr std::size_t kMinNormalRequestL = 13;	//kind(1) + reqId(2) + fixed_req(8) + cbor(>=1) + crc(1)
constexpr std::size_t kMinNormalErrorL = 10;	//kind(1) + reqId(2) + fixed_err(5) + cbor(>=1) + crc(1)
constexpr std::size_t kMinNormalBodyL = 5;		//kind(1) + reqId(2) + cbor(>=1) + crc(1)
constexpr std::size_t kGoawayL = 8;				//kind(1) + reqId(2) + lastId(2) + reason(2) + crc(1)

std::optional<ServiceFrameKind> known_base_kind(std::uint8_t base) noexcept {
	if (base < static_cast<std::uint8_t>(ServiceFrameKind::request) ||
		base > static_cast<std::uint8_t>(ServiceFrameKind::goaway)) {
		return std::nullopt;
	}
	return static_cast<ServiceFrameKind>(base);
}

bool valid_kind_and_length(ServiceFrameKind base, bool chunked, bool end_stream, std::uint16_t length) noexcept {
	switch (base) {
	case ServiceFrameKind::ping:
	case ServiceFrameKind::pong:
		return !chunked && !end_stream && length == kServiceFrameMinLength;
	case ServiceFrameKind::goaway:
		return !chunked && end_stream && length == kGoawayL;
	case ServiceFrameKind::request:
		return end_stream && length >= (chunked ? kServiceFrameChunkMinLength : kMinNormalRequestL);
	case ServiceFrameKind::error:
		return end_stream && length >= (chunked ? kServiceFrameChunkMinLength : kMinNormalErrorL);
	case ServiceFrameKind::response:
	case ServiceFrameKind::push:
		return length >= (chunked ? kServiceFrameChunkMinLength : kMinNormalBodyL);
	}
	return false;
}

bool valid_request_id(ServiceFrameKind base, std::uint16_t request_id) noexcept {
	if (base == ServiceFrameKind::goaway) return request_id == 0;
	return request_id != 0;
}

bool can_chunk_kind(ServiceFrameKind kind) noexcept {
	return kind == ServiceFrameKind::request || kind == ServiceFrameKind::response ||
		kind == ServiceFrameKind::error || kind == ServiceFrameKind::push;
}

void put_var15(std::string& out, std::uint16_t length) {
	if (length <= 127) {
		out.push_back(static_cast<char>(length));
	} else {
		out.push_back(static_cast<char>(0x80u | (length >> 8)));
		out.push_back(static_cast<char>(length & 0xFFu));
	}
}

struct Var15Result {
	ServiceFramePeekStatus status = ServiceFramePeekStatus::incomplete;
	std::size_t prefix_bytes = 0;
	std::uint16_t length = 0;
};

Var15Result decode_var15(std::string_view bytes, std::size_t max_wire_bytes) noexcept {
	if (bytes.empty()) return { ServiceFramePeekStatus::incomplete, 0, 0 };
	const auto first = static_cast<std::uint8_t>(bytes[0]);
	std::size_t prefix = 1;
	std::uint16_t length = 0;
	if ((first & 0x80u) == 0) {
		length = first;
		if (length < kServiceFrameMinLength) return { ServiceFramePeekStatus::invalid, 0, 0 };
	} else {
		if (bytes.size() < 2) return { ServiceFramePeekStatus::incomplete, 0, 0 };
		prefix = 2;
		const auto second = static_cast<std::uint8_t>(bytes[1]);
		length = static_cast<std::uint16_t>((static_cast<std::uint16_t>(first & 0x7Fu) << 8) | second);
		//127 以下の 2B 表現 (0x8000..0x807F) は非正規、32765 超 (0xFFFE/FFFF) は上限超過
		if (length < 128 || length > kServiceFrameMaxLength) return { ServiceFramePeekStatus::invalid, 0, 0 };
	}
	const std::size_t wire_bytes = prefix + length;
	if (wire_bytes > max_wire_bytes || wire_bytes > kServiceFrameMaxWireBytes) {
		return { ServiceFramePeekStatus::invalid, 0, 0 };
	}
	return { ServiceFramePeekStatus::ok, prefix, length };
}

std::uint16_t next_local_chunk_id(std::uint16_t current, std::uint16_t first_id) noexcept {
	std::uint16_t candidate = current == 65535u ? 1u : static_cast<std::uint16_t>(current + 1u);
	if (candidate == first_id) {
		candidate = candidate == 65535u ? 1u : static_cast<std::uint16_t>(candidate + 1u);
	}
	return candidate;
}

}

std::uint8_t crc8_autosar(std::string_view data) noexcept {
	std::uint8_t crc = kCrc8AutosarInit;
	const auto* ptr = reinterpret_cast<const std::uint8_t*>(data.data());
	std::size_t len = data.size();
	while (len >= 8) {
		crc = static_cast<std::uint8_t>(
			kCrc8Tables[7][crc ^ ptr[0]] ^
			kCrc8Tables[6][ptr[1]] ^
			kCrc8Tables[5][ptr[2]] ^
			kCrc8Tables[4][ptr[3]] ^
			kCrc8Tables[3][ptr[4]] ^
			kCrc8Tables[2][ptr[5]] ^
			kCrc8Tables[1][ptr[6]] ^
			kCrc8Tables[0][ptr[7]]);
		ptr += 8;
		len -= 8;
	}
	while (len-- > 0) {
		crc = kCrc8Tables[0][crc ^ *ptr++];
	}
	return static_cast<std::uint8_t>(crc ^ kCrc8AutosarXorOut);
}

std::uint32_t crc32c_update(std::uint32_t crc, std::string_view data) noexcept {
	const auto* ptr = reinterpret_cast<const std::uint8_t*>(data.data());
	const std::size_t len = data.size();
#if ((defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)) || (defined(_MSC_VER) && defined(_M_X64))
	if (cpu_has_sse42()) return crc32c_hw_x64(crc, ptr, len);
#elif defined(__ARM_FEATURE_CRC32)
	std::size_t i = 0;
	while (i + 8 <= len) {
		std::uint64_t word = 0;
		std::memcpy(&word, ptr + i, sizeof(word));
		crc = __crc32cd(crc, word);
		i += 8;
	}
	while (i < len) crc = __crc32cb(crc, ptr[i++]);
	return crc;
#endif
	return crc32c_sw(crc, ptr, len);
}

std::uint32_t crc32c(std::string_view data) noexcept {
	return crc32c_update(0xFFFFFFFFu, data) ^ 0xFFFFFFFFu;
}

ServiceFrameSide service_frame_side(ServiceFrameKind kind) {
	switch (kind) {
	case ServiceFrameKind::request: return ServiceFrameSide::callee;
	case ServiceFrameKind::response:
	case ServiceFrameKind::error:
	case ServiceFrameKind::push: return ServiceFrameSide::caller;
	case ServiceFrameKind::ping:
	case ServiceFrameKind::pong:
	case ServiceFrameKind::goaway: break;
	}
	return ServiceFrameSide::link;
}

std::size_t service_frame_max_normal_body(std::size_t frame_budget) noexcept {
	if (frame_budget > kServiceFrameMaxWireBytes) frame_budget = kServiceFrameMaxWireBytes;
	if (frame_budget < 5) return 0;
	if (frame_budget <= 128) return frame_budget - 5;
	if (frame_budget == 129) return 123;
	return frame_budget - 6;
}

std::size_t service_frame_max_chunk_fragment(std::size_t frame_budget) noexcept {
	if (frame_budget > kServiceFrameMaxWireBytes) frame_budget = kServiceFrameMaxWireBytes;
	if (frame_budget < 10) return 0;
	if (frame_budget <= 128) return frame_budget - 9;
	if (frame_budget == 129) return 119;
	return frame_budget - 10;
}

ServiceFramePeek peek_service_frame_wire_size(std::string_view bytes, std::size_t max_wire_bytes) noexcept {
	const auto parsed = decode_var15(bytes, max_wire_bytes);
	if (parsed.status != ServiceFramePeekStatus::ok) return { parsed.status, 0 };
	return { ServiceFramePeekStatus::ok, parsed.prefix_bytes + parsed.length };
}

std::optional<std::string> encode_service_frame(ServiceFrameKind kind, std::uint16_t request_id,
	std::string_view body, bool end_stream) {
	if (!valid_request_id(kind, request_id)) return std::nullopt;
	const auto length = lorica::checked_add(body.size(), kServiceFrameMinLength);
	const auto field = length ? lorica::narrow<std::uint16_t>(*length) : std::nullopt;
	if (!field || *field > kServiceFrameMaxLength) return std::nullopt;
	if (!valid_kind_and_length(kind, false, end_stream, *field)) return std::nullopt;

	const std::size_t prefix = *field <= 127 ? 1 : 2;
	std::string out;
	out.reserve(prefix + *field);
	put_var15(out, *field);
	const std::uint8_t kind_byte = static_cast<std::uint8_t>(
		static_cast<std::uint8_t>(kind) | (end_stream ? kServiceFrameKindFlagEndStream : 0u));
	put_big_endian(out, kind_byte);
	put_big_endian(out, request_id);
	out.append(body);
	put_big_endian(out, crc8_autosar(out));
	return out;
}

std::optional<std::string> encode_service_chunk(ServiceFrameKind base_kind, std::uint16_t request_id,
	std::uint16_t first_id, std::uint16_t next_id, std::string_view fragment, bool end_stream) {
	if (!can_chunk_kind(base_kind) || request_id == 0 || first_id == 0 || fragment.empty()) return std::nullopt;
	//1 チャンク完結・自己リンク・firstId への戻りリンクを禁止
	if (request_id == first_id && next_id == 0) return std::nullopt;
	if (next_id != 0 && (next_id == request_id || next_id == first_id)) return std::nullopt;
	const auto length = lorica::checked_add(fragment.size(), kServiceFrameMinLength + kServiceFrameChunkTrailerBytes);
	const auto field = length ? lorica::narrow<std::uint16_t>(*length) : std::nullopt;
	if (!field || *field > kServiceFrameMaxLength) return std::nullopt;
	if (!valid_kind_and_length(base_kind, true, end_stream, *field)) return std::nullopt;

	const std::size_t prefix = *field <= 127 ? 1 : 2;
	std::string out;
	out.reserve(prefix + *field);
	put_var15(out, *field);
	const std::uint8_t kind_byte = static_cast<std::uint8_t>(
		kServiceFrameKindFlagChunk | (end_stream ? kServiceFrameKindFlagEndStream : 0u) |
		static_cast<std::uint8_t>(base_kind));
	put_big_endian(out, kind_byte);
	put_big_endian(out, request_id);
	out.append(fragment);
	put_big_endian(out, first_id);
	put_big_endian(out, next_id);
	put_big_endian(out, crc8_autosar(out));
	return out;
}

std::optional<std::vector<std::string>> encode_service_message(ServiceFrameKind kind,
	std::uint16_t request_id, std::string_view body, bool end_stream,
	std::size_t frame_budget, std::size_t max_logical_body) {
	if (frame_budget < 5 || frame_budget > kServiceFrameMaxWireBytes) return std::nullopt;
	if (body.size() > max_logical_body) return std::nullopt;

	const std::size_t max_normal = service_frame_max_normal_body(frame_budget);
	if (body.size() <= max_normal) {
		auto frame = encode_service_frame(kind, request_id, body, end_stream);
		if (!frame) return std::nullopt;
		std::vector<std::string> frames;
		frames.push_back(std::move(*frame));
		return frames;
	}

	if (!can_chunk_kind(kind) || request_id == 0) return std::nullopt;
	const std::size_t max_frag = service_frame_max_chunk_fragment(frame_budget);
	if (max_frag == 0) return std::nullopt;
	//16bit 局所チャンク ID 空間 (1..65535) を超える分割数は表現できない
	const std::size_t total_chunks = (body.size() + max_frag - 1) / max_frag;
	if (total_chunks < 2 || total_chunks > 65535) return std::nullopt;

	std::vector<std::string> frames;
	frames.reserve(total_chunks);
	std::uint16_t cur_id = request_id;
	std::size_t offset = 0;
	for (std::size_t idx = 0; idx < total_chunks; ++idx) {
		const bool last = idx + 1 == total_chunks;
		const std::size_t take = last ? body.size() - offset : max_frag;
		const std::uint16_t next_id = last ? 0u : next_local_chunk_id(cur_id, request_id);
		auto chunk = encode_service_chunk(kind, cur_id, request_id, next_id, body.substr(offset, take), end_stream);
		if (!chunk) return std::nullopt;
		frames.push_back(std::move(*chunk));
		offset += take;
		cur_id = next_id;
	}
	return frames;
}

std::string encode_service_goaway(const ServiceGoawayView& goaway) {
	std::string body;
	body.reserve(4);
	put_big_endian(body, goaway.last_accepted_id);
	put_big_endian(body, goaway.reason_code);
	return body;
}

std::optional<ServiceGoawayView> decode_service_goaway(std::string_view body) noexcept {
	if (body.size() != 4) return std::nullopt;
	auto reader = reader_of(body);
	const auto last_id = reader.read_big_endian<std::uint16_t>();
	const auto reason = reader.read_big_endian<std::uint16_t>();
	if (!last_id || !reason) return std::nullopt;
	return ServiceGoawayView{ *last_id, *reason };
}

void ServiceFrameReader::append(std::string_view chunk) noexcept {
	if (failed_) return;
	if (position_ > 0) {
		buffer_.erase(0, position_);
		position_ = 0;
	}
	buffer_.append(chunk);
}

std::optional<ServiceFrame> ServiceFrameReader::next() noexcept {
	if (failed_) return std::nullopt;
	const std::string_view rest = std::string_view(buffer_).substr(position_);
	const auto len = decode_var15(rest, max_wire_bytes_);
	if (len.status == ServiceFramePeekStatus::incomplete) return std::nullopt;
	if (len.status == ServiceFramePeekStatus::invalid) {
		failed_ = true;
		return std::nullopt;
	}

	auto reader = reader_of(rest.substr(len.prefix_bytes));
	const auto kind_field = reader.read_big_endian<std::uint8_t>();
	if (!kind_field) return std::nullopt;
	if ((*kind_field & kServiceFrameKindMaskReserved) != 0) {
		failed_ = true;
		return std::nullopt;
	}
	const auto base = known_base_kind(static_cast<std::uint8_t>(*kind_field & kServiceFrameKindMaskBase));
	const bool chunked = (*kind_field & kServiceFrameKindFlagChunk) != 0;
	const bool end_stream = (*kind_field & kServiceFrameKindFlagEndStream) != 0;
	if (!base || !valid_kind_and_length(*base, chunked, end_stream, len.length)) {
		failed_ = true;
		return std::nullopt;
	}

	const auto request_id = reader.read_big_endian<std::uint16_t>();
	if (!request_id) return std::nullopt;
	if (!valid_request_id(*base, *request_id)) {
		failed_ = true;
		return std::nullopt;
	}

	const std::size_t wire_bytes = len.prefix_bytes + len.length;
	if (rest.size() < wire_bytes) return std::nullopt;

	const std::string_view wire = rest.substr(0, wire_bytes);
	const auto wire_crc = static_cast<std::uint8_t>(wire.back());
	if (crc8_autosar(wire.substr(0, wire_bytes - 1)) != wire_crc) {
		failed_ = true;
		return std::nullopt;
	}

	ServiceFrame frame{};
	frame.kind = *base;
	frame.request_id = *request_id;
	frame.end_stream = end_stream;
	frame.chunked = chunked;

	const std::size_t payload_offset = len.prefix_bytes + 3;	//kind(1) + requestId(2)
	if (!chunked) {
		const std::size_t body_size = len.length - kServiceFrameMinLength;
		frame.body.assign(rest.substr(payload_offset, body_size));
	} else {
		const std::size_t frag_size = len.length - (kServiceFrameMinLength + kServiceFrameChunkTrailerBytes);
		auto trailer = reader_of(rest.substr(payload_offset + frag_size, kServiceFrameChunkTrailerBytes));
		const auto first_id = trailer.read_big_endian<std::uint16_t>();
		const auto next_id = trailer.read_big_endian<std::uint16_t>();
		if (!first_id || !next_id || *first_id == 0 ||
			(*request_id == *first_id && *next_id == 0) ||
			(*next_id != 0 && (*next_id == *request_id || *next_id == *first_id))) {
			failed_ = true;
			return std::nullopt;
		}
		frame.first_id = *first_id;
		frame.next_id = *next_id;
		frame.body.assign(rest.substr(payload_offset, frag_size));
	}

	position_ += wire_bytes;
	return frame;
}

std::optional<ServiceFrame> ServiceFrameReassembler::push(ServiceFrame&& frame, Clock::time_point now) {
	if (failed_) return std::nullopt;
	if (frame.kind == ServiceFrameKind::ping || frame.kind == ServiceFrameKind::pong ||
		frame.kind == ServiceFrameKind::goaway) {
		return std::move(frame);
	}

	const std::uint16_t logical_id = frame.chunked ? frame.first_id : frame.request_id;
	const std::uint32_t key = make_key(frame.kind, logical_id);

	if (!frame.chunked) {
		//同一 (dirBit, firstId) でチャンク再構築が進行中の割込 (例: response チャンク中の push) を禁止
		if (active_.contains(key) || frame.body.size() > limits_.max_logical_body) {
			failed_ = true;
			return std::nullopt;
		}
		return std::move(frame);
	}

	const auto it = active_.find(key);
	if (it == active_.end()) {
		if (frame.request_id != frame.first_id || frame.next_id == 0 || frame.next_id == frame.first_id ||
			frame.body.size() < limits_.min_non_final_fragment ||
			frame.body.size() > limits_.max_logical_body ||
			active_.size() >= limits_.max_concurrent ||
			limits_.max_chunks < 2 ||
			total_bytes_ + frame.body.size() > limits_.max_total_bytes) {
			failed_ = true;
			return std::nullopt;
		}
		Entry entry{};
		entry.base_kind = frame.kind;
		entry.end_stream = frame.end_stream;
		entry.expected_next_id = frame.next_id;
		entry.chunks = 1;
		entry.started_at = now;
		entry.seen_ids.insert(frame.first_id);
		entry.seen_ids.insert(frame.next_id);
		total_bytes_ += frame.body.size();
		entry.body = std::move(frame.body);
		active_.emplace(key, std::move(entry));
		return std::nullopt;
	}

	Entry& entry = it->second;
	if (limits_.timeout.count() > 0 && now > entry.started_at && (now - entry.started_at) > limits_.timeout) {
		failed_ = true;
		return std::nullopt;
	}
	if (frame.kind != entry.base_kind || frame.end_stream != entry.end_stream ||
		frame.request_id != entry.expected_next_id || entry.chunks >= limits_.max_chunks) {
		failed_ = true;
		return std::nullopt;
	}
	const bool is_final = frame.next_id == 0;
	if (is_final) {
		if (frame.body.empty()) {
			failed_ = true;
			return std::nullopt;
		}
	} else {
		if (frame.body.size() < limits_.min_non_final_fragment || entry.seen_ids.contains(frame.next_id)) {
			failed_ = true;
			return std::nullopt;
		}
	}
	if (entry.body.size() + frame.body.size() > limits_.max_logical_body ||
		total_bytes_ + frame.body.size() > limits_.max_total_bytes) {
		failed_ = true;
		return std::nullopt;
	}

	if (!is_final) {
		entry.seen_ids.insert(frame.next_id);
		entry.expected_next_id = frame.next_id;
		entry.chunks += 1;
		entry.body.append(frame.body);
		total_bytes_ += frame.body.size();
		return std::nullopt;
	}

	total_bytes_ -= entry.body.size();
	entry.body.append(frame.body);
	ServiceFrame completed{};
	completed.kind = entry.base_kind;
	completed.request_id = logical_id;
	completed.end_stream = entry.end_stream;
	completed.chunked = false;
	completed.body = std::move(entry.body);
	active_.erase(it);
	return completed;
}

bool ServiceFrameReassembler::check_timeouts(Clock::time_point now) noexcept {
	if (failed_) return false;
	if (limits_.timeout.count() <= 0) return true;
	for (const auto& [key, entry] : active_) {
		if (now > entry.started_at && (now - entry.started_at) > limits_.timeout) {
			failed_ = true;
			return false;
		}
	}
	return true;
}

void ServiceFrameReassembler::reset() noexcept {
	active_.clear();
	total_bytes_ = 0;
	failed_ = false;
}

}
