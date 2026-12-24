// Domain: service-chain
//フレームの分割と body の復号。塊の切れ目によらず、同じフレームが取り出せる
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "portus/service_frame.hpp"

namespace {

constexpr std::size_t kMaxLength = 4096;

struct Outcome {
	std::vector<std::string> frames;
	bool failed = false;
	bool operator==(const Outcome&) const = default;
};

Outcome split(std::string_view input, std::size_t step) {
	portus::ServiceFrameReader reader(kMaxLength);
	Outcome outcome;
	for (std::size_t at = 0; at < input.size(); at += step) {
		reader.append(input.substr(at, step));
		while (const auto frame = reader.next()) {
			auto wire = portus::encode_service_frame(frame->kind, frame->request_id, frame->body);
			if (!wire) std::abort();
			outcome.frames.push_back(std::move(*wire));
		}
	}
	outcome.failed = reader.failed();
	return outcome;
}

void check_bodies(std::string_view body) {
	if (const auto request = portus::decode_service_request(body)) {
		if (portus::encode_service_request(*request) != body) std::abort();
	}
	if (const auto error = portus::decode_service_error(body)) {
		if (!portus::decode_service_error(portus::encode_service_error(*error))) std::abort();
	}
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
	const std::string input(data, data + size);
	const Outcome whole = split(input, input.size() + 1);
	if (!(whole == split(input, 1)) || !(whole == split(input, 7))) std::abort();
	check_bodies(input);
	return 0;
}
