// Domain: service-chain
//画面と子プロセスから届く文字列の読み取り。塊の切れ目によらず同じ行になり、受け付けた値は書き直して読める
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "portus/cbor.hpp"
#include "portus/chain_json.hpp"

namespace {

constexpr std::size_t kMaxLine = 256;

struct Split {
	std::vector<std::string> lines;
	bool failed = false;
	bool operator==(const Split&) const = default;
};

Split split(std::string_view input, std::size_t step) {
	portus::ChainLineReader reader(kMaxLine);
	Split out;
	for (std::size_t at = 0; at < input.size(); at += step) {
		reader.append(input.substr(at, step));
		while (auto line = reader.next()) out.lines.push_back(std::move(*line));
	}
	out.failed = reader.failed();
	return out;
}

void require(bool condition) {
	if (!condition) std::abort();
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
	const std::string input(data, data + size);
	if (size > 0) require(split(input, 1) == split(input, size));

	if (const auto json = portus::parse_chain_json(input); json.value) {
		const auto encoded = portus::cbor_encode(*json.value);
		require(encoded.bytes && portus::cbor_decode(*encoded.bytes).value.has_value());
	}
	if (const auto start = portus::parse_chain_start(input); start.value) {
		require(portus::parse_chain_start(portus::chain_line_start(start.value->params)).value.has_value());
	}
	if (const auto cancel = portus::parse_chain_line_cancel(input); cancel.value) {
		require(portus::parse_chain_line_cancel(portus::chain_line_cancel(*cancel.value)).value == cancel.value);
	}
	const auto line = portus::parse_chain_line(input);
	require(!line.value || line.value->envelope.has_value() != line.value->notice.has_value());
	const auto message = portus::parse_chain_screen_message(input);
	require((message.kind == portus::ChainScreenMessage::Kind::request) != std::holds_alternative<std::monostate>(message.request));
	(void)portus::parse_chain_http_read(input, "1", input);
	(void)portus::parse_chain_http_cancel("c", "1", input);
	return 0;
}
