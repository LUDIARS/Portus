// Domain: service-chain
#pragma once
//受付に渡される値の検査。保存した record と封筒が、あとで必ず読めるようにする
#include <algorithm>
#include <cstddef>
#include <string_view>

#include "portus/chain_host.hpp"

namespace portus::chain_detail {

inline constexpr std::size_t kDigestBytes = 64;
inline constexpr std::size_t kMaxSubjectBytes = 256;

inline bool is_digest(std::string_view text) {
	return text.size() == kDigestBytes && std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

inline bool is_subject(std::string_view text) {
	return !text.empty() && text.size() <= kMaxSubjectBytes;
}

inline bool is_peer(const ChainPeer& peer) {
	return chain_id_valid(peer.service) && (peer.subject.empty() || is_subject(peer.subject));
}

//宣言の誤り (サービスの側の誤り)
inline bool is_declared(const ChainOperation& operation) {
	return chain_name_valid(operation.root_name) && operation.timeout_ms > 0 && operation.wait_ms > 0 && operation.retain_ms >= 0
		&& operation.required_units > 0 && operation.required_depth > 0 && (operation.durable || !operation.status_only);
}

}
