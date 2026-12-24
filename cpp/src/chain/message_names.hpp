// Domain: service-chain
#pragma once
//列挙値の名前からの引き当て。名前の正本は to_string
#include <initializer_list>
#include <optional>
#include <string_view>

#include "portus/chain_message.hpp"

namespace portus::chain_detail {

template <class E>
std::optional<E> find_by_name(std::string_view name, std::initializer_list<E> values) {
	for (const E value : values) {
		if (name == to_string(value)) return value;
	}
	return std::nullopt;
}

inline std::optional<UnitStatus> find_status(std::string_view name) {
	using enum UnitStatus;
	return find_by_name(name, { accepted, running, succeeded, failed, cancelled, timed_out, skipped });
}

inline std::optional<ChainState> find_state(std::string_view name) {
	using enum ChainState;
	return find_by_name(name, { pending, succeeded, failed, cancelled, timed_out });
}

inline std::optional<UnitEffect> find_effect(std::string_view name) {
	using enum UnitEffect;
	return find_by_name(name, { none, committed, partial, unknown });
}

inline std::optional<CancelDisposition> find_disposition(std::string_view name) {
	using enum CancelDisposition;
	return find_by_name(name, { requested, already_requested, already_terminal });
}

}
