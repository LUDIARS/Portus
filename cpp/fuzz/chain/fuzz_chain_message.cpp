// Domain: service-chain
//メッセージの読み取り。受け付けた封筒と ctx は、書き直して読み直すと同じ値になる
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "portus/chain_host.hpp"
#include "portus/chain_message.hpp"

template <class Parsed, class Parse>
static void check(const Parsed& parsed, Parse parse) {
	if (parsed.value.has_value() != parsed.problem.empty()) std::abort();
	if (!parsed.value) return;
	const auto again = parse(to_json(*parsed.value));
	if (!again.value || !(*again.value == *parsed.value)) std::abort();
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
	const std::string input(data, data + size);
	portus::Json json;
	try {
		json = portus::Json::parse(input, 16);
	} catch (const portus::JsonError&) {
		return 0;	//JSON として読めない入力は、この入口まで来ない
	}
	check(portus::parse_chain_envelope(json), portus::parse_chain_envelope);
	check(portus::parse_chain_context(json), portus::parse_chain_context);
	check(portus::parse_read_chain(json), portus::parse_read_chain);
	check(portus::parse_cancel_chain(json), portus::parse_cancel_chain);
	check(portus::parse_cancel_chain_reply(json), portus::parse_cancel_chain_reply);
	const auto record = portus::parse_chain_record(json);
	if (record.value.has_value() != record.problem.empty()) std::abort();
	if (record.value && !portus::parse_chain_record(to_json(*record.value)).value) std::abort();
	return 0;
}
