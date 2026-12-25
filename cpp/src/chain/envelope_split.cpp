// Domain: service-chain
#include "portus/chain_envelope_split.hpp"

#include <algorithm>
#include <utility>

#include "value_size.hpp"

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

namespace {

//body の残り。CBOR の受け手は、値とキーの数にも上限を持つ
struct Room {
	std::size_t bytes;
	std::size_t items;
	bool fits(const Room& needed) const { return needed.bytes <= bytes && needed.items <= items; }
	void take(const Room& used) {
		bytes -= (std::min)(bytes, used.bytes);
		items -= (std::min)(items, used.items);
	}
};

Room size_of(const Json& json, ChainEncoding encoding) {
	return { encode(json, encoding).size() + 1, chain_detail::count_items(json) + 1 };
}

}

std::vector<ChainEnvelope> split_chain_envelope(ChainEnvelope envelope, ChainEncoding encoding, std::size_t max_bytes) {
	const Room whole{ max_bytes, CborLimits{}.max_items };
	const Json json = to_json(envelope);
	if (encode(json, encoding).size() <= whole.bytes && chain_detail::count_items(json) <= whole.items) return { std::move(envelope) };
	const ChainEnvelope header{ envelope.chain, envelope.call, envelope.seq, ChainState::pending, std::nullopt, {} };
	Room empty = whole;
	Room header_size = size_of(to_json(header), encoding);
	header_size.bytes += kSlack;
	empty.take(header_size);
	const Room data_size = envelope.data ? size_of(*envelope.data, encoding) : Room{ 0, 0 };

	std::vector<ChainEnvelope> pieces{ header };
	Room room = empty;
	for (std::size_t i = 0; i < envelope.trace.size(); ++i) {
		const Room row_size = size_of(to_json(envelope.trace[i]), encoding);
		Room needed = row_size;
		if (i + 1 == envelope.trace.size()) {	//最後の行の封筒には data も入る
			needed.bytes += data_size.bytes + kSlack;
			needed.items += data_size.items;
		}
		if (!pieces.back().trace.empty() && !room.fits(needed)) {
			pieces.back().seq = pieces.back().trace.back().seq;
			pieces.push_back(header);
			room = empty;
		}
		pieces.back().trace.push_back(std::move(envelope.trace[i]));
		room.take(row_size);
	}
	pieces.back().state = envelope.state;
	pieces.back().data = std::move(envelope.data);
	return pieces;
}

}
