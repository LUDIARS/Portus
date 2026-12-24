// Domain: service-chain
#include "portus/cbor.hpp"

namespace portus {

const char* to_string(CborFailure failure) {
	switch (failure) {
	case CborFailure::none: return "none";
	case CborFailure::too_large: return "too_large";
	case CborFailure::too_many_items: return "too_many_items";
	case CborFailure::too_deep: return "too_deep";
	case CborFailure::truncated: return "truncated";
	case CborFailure::trailing_bytes: return "trailing_bytes";
	case CborFailure::not_shortest: return "not_shortest";
	case CborFailure::unsupported_type: return "unsupported_type";
	case CborFailure::integer_range: return "integer_range";
	case CborFailure::invalid_text: return "invalid_text";
	case CborFailure::invalid_key: return "invalid_key";
	case CborFailure::duplicate_key: return "duplicate_key";
	}
	return "unknown";
}

}
