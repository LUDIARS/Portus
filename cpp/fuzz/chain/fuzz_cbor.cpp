// Domain: service-chain
//CBOR の復号。受け付けた値は、書き直して読み直すと同じ値になる
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

#include "portus/cbor.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
	const std::string input(data, data + size);
	const auto decoded = portus::cbor_decode(input);
	if (decoded.value.has_value() != (decoded.failure == portus::CborFailure::none)) std::abort();
	if (!decoded.value) return 0;
	const auto encoded = portus::cbor_encode(*decoded.value);
	//長さと整数は最短の形だけを受けるので、書き直した長さは変わらない (変わりうるのはキーの順だけ)
	if (!encoded.bytes || encoded.bytes->size() != input.size()) std::abort();
	const auto again = portus::cbor_decode(*encoded.bytes);
	if (!again.value || portus::cbor_encode(*again.value).bytes != encoded.bytes) std::abort();
	return 0;
}
