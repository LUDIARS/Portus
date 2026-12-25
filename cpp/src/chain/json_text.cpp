// Domain: service-chain
#include "json_text.hpp"

#include <algorithm>
#include <utility>

#include "portus/cbor.hpp"
#include "portus/util.hpp"
#include "service_bytes.hpp"

namespace portus {

using namespace chain_detail;

namespace {

constexpr std::size_t kMaxCodeBytes = 64;

//文字列の外にある : の数。読めた JSON では、書かれた key の数と同じ
std::size_t count_written_keys(std::string_view text) {
	std::size_t count = 0;
	bool in_string = false;
	for (std::size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (in_string && c == '\\') ++i;
		else if (c == '"') in_string = !in_string;
		else if (!in_string && c == ':') ++count;
	}
	return count;
}

std::size_t count_kept_keys(const Json& value) {
	std::size_t count = value.members().size();
	for (const Json& item : value.items()) count += count_kept_keys(item);
	for (const auto& member : value.members()) count += count_kept_keys(member.second);
	return count;
}

template <class T>
ChainParsed<T> failed(std::string problem) {
	ChainParsed<T> out;
	out.problem = std::move(problem);
	return out;
}

}

ChainParsed<Json> parse_chain_json(std::string_view text, std::size_t max_bytes) noexcept {
	return read_safely<Json>([&]() -> ChainParsed<Json> {
		CborLimits limits;
		limits.max_bytes = (std::max)(max_bytes, limits.max_bytes);
		JsonParseLimits parse_limits;
		parse_limits.max_bytes = max_bytes;
		parse_limits.max_values = limits.max_items;
		parse_limits.max_depth = limits.max_depth;
		parse_limits.lone_surrogates = JsonLoneSurrogate::keep;	//置き換えずに残し、CBOR の検査で拒否する
		Json json;
		try {
			json = Json::parse(text, parse_limits);
		} catch (const JsonLimitError&) {
			return failed<Json>("too large");
		} catch (const JsonError&) {
			return failed<Json>("not JSON");
		}
		if (count_written_keys(text) != count_kept_keys(json)) return failed<Json>("duplicate key");
		//型と範囲の検査は CBOR に任せる。同じ値がどちらの経路でも通る
		const auto encoded = cbor_encode(json, limits);
		if (!encoded.bytes) return failed<Json>(to_string(encoded.failure));
		return { std::move(json), {} };
	});
}

ChainNotice chain_notice(ChainError error) {
	return { to_string(error), chain_error_retryable(error), to_string(error) };
}

ChainParsed<ChainStart> parse_chain_start(std::string_view text) noexcept {
	return read_safely<ChainStart>([&]() -> ChainParsed<ChainStart> {
		auto json = parse_chain_json(text);
		if (!json.value) return failed<ChainStart>(std::move(json.problem));
		if (!json.value->is_object()) return failed<ChainStart>("not a map");
		auto context = parse_chain_context(json.value->at("ctx"));
		if (!context.value) return failed<ChainStart>("ctx: " + context.problem);
		return { ChainStart{ std::move(*json.value), std::move(*context.value) }, {} };
	});
}

namespace chain_detail {

bool refusal_code_valid(std::string_view text) {
	return !text.empty() && text.size() <= kMaxCodeBytes && utf8_valid(text);
}

bool notice_message_valid(std::string_view text) {
	return text.size() <= service_detail::kMaxErrorMessageBytes && utf8_valid(text);
}

void put_notice(Json& to, const ChainNotice& notice) {
	to.set("code", notice.code);
	to.set("retryable", notice.retryable);
	to.set("message", std::string(service_detail::truncate_text(notice.message, service_detail::kMaxErrorMessageBytes)));
}

ChainNotice notice_of(const ChainOutgoing& frame) {
	return chain_notice(frame.error.value_or(ChainError::unavailable));
}

std::string wrap_envelope(std::string_view type, std::string_view extra, std::string_view envelope) {
	std::string out = "{\"type\":\"";
	out.append(type).append("\",").append(extra).append("\"envelope\":").append(envelope).append("}");
	return out;
}

}

}
