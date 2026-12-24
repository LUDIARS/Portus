// Domain: service-chain
#include "portus/chain_envelope_split.hpp"

#include <utility>

#include "portus/cbor.hpp"

namespace portus {

namespace {

//数の桁が増える分と、配列の区切り
constexpr std::size_t kSlack = 32;

std::string encode(const Json& json, ChainEncoding encoding) {
	if (encoding == ChainEncoding::json) return json.dump();
	CborLimits limits;
	limits.max_bytes = static_cast<std::size_t>(-1);
	limits.max_items = static_cast<std::size_t>(-1);
	return cbor_encode(json, limits).bytes.value_or(std::string());
}

}

std::string encode_chain_envelope(const ChainEnvelope& envelope, ChainEncoding encoding) {
	return encode(to_json(envelope), encoding);
}

std::vector<ChainEnvelope> split_chain_envelope(ChainEnvelope envelope, ChainEncoding encoding, std::size_t max_bytes) {
	if (encode_chain_envelope(envelope, encoding).size() <= max_bytes) return { std::move(envelope) };
	const ChainEnvelope header{ envelope.chain, envelope.call, envelope.seq, ChainState::pending, std::nullopt, {} };
	const std::size_t header_bytes = encode_chain_envelope(header, encoding).size() + kSlack;
	const std::size_t data_bytes = envelope.data ? encode(*envelope.data, encoding).size() + kSlack : 0;

	std::vector<ChainEnvelope> pieces{ header };
	std::size_t used = header_bytes;
	for (std::size_t i = 0; i < envelope.trace.size(); ++i) {
		const std::size_t row_bytes = encode(to_json(envelope.trace[i]), encoding).size() + 1;
		//最後の行の封筒には data も入る
		const std::size_t needed = row_bytes + (i + 1 == envelope.trace.size() ? data_bytes : 0);
		if (!pieces.back().trace.empty() && used + needed > max_bytes) {
			pieces.back().seq = pieces.back().trace.back().seq;
			pieces.push_back(header);
			used = header_bytes;
		}
		pieces.back().trace.push_back(std::move(envelope.trace[i]));
		used += row_bytes;
	}
	pieces.back().state = envelope.state;
	pieces.back().data = std::move(envelope.data);
	return pieces;
}

}
