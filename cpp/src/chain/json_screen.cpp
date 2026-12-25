// Domain: service-chain
#include <charconv>
#include <limits>
#include <system_error>
#include <utility>

#include "json_text.hpp"

namespace portus {

using namespace chain_detail;

namespace {

constexpr std::string_view kChainTypePrefix = "chain.";
constexpr std::string_view kAfterSeq = "afterSeq=";
constexpr std::int64_t kMaxRequestId = (std::numeric_limits<std::uint32_t>::max)();

std::string_view screen_type(ServiceFrameKind kind) {
	return kind == ServiceFrameKind::push ? "chain.push" : "chain.response";
}

Json screen_head(std::string_view type, std::uint32_t request_id) {
	Json out = Json::object();
	out.set("type", type);
	out.set("requestId", request_id);
	return out;
}

std::string error_body(const ChainNotice& notice) {
	Json error = Json::object();
	put_notice(error, notice);
	Json out = Json::object();
	out.set("error", std::move(error));
	return out.dump();
}

//path と query の値を、WebSocket と同じ検査に通す
template <class T, class Parse>
ChainParsed<T> parse_with_path(Json fields, std::string_view chain, std::string_view call, Parse parse) {
	fields.set("chain", chain);
	fields.set("call", call);
	return parse(fields);
}

//type と requestId を除いた残り
Json request_fields(const Json& message) {
	Json out = Json::object();
	for (const auto& [key, value] : message.members()) {
		if (key != "type" && key != "requestId") out.set(key, value);
	}
	return out;
}

template <class T>
void take_request(ChainParsed<T> parsed, ChainScreenMessage& out) {
	if (parsed.value) {
		out.kind = ChainScreenMessage::Kind::request;
		out.request = std::move(*parsed.value);
	} else {
		out.kind = ChainScreenMessage::Kind::refused;
		out.problem = std::move(parsed.problem);
	}
}

ChainScreenMessage read_screen_message(std::string_view text) {
	ChainScreenMessage out;
	std::string type;
	try {
		//相乗りしているほかのメッセージは、チェーンの上限に縛られない
		type = Json::parse(text).at("type").as_string();
	} catch (const JsonError&) {
		return out;
	}
	if (!type.starts_with(kChainTypePrefix)) return out;

	out.kind = ChainScreenMessage::Kind::broken;
	if (type != "chain.read" && type != "chain.cancel") {
		out.problem = "type: not accepted from a screen";
		return out;
	}
	auto json = parse_chain_json(text);
	if (!json.value) {
		out.problem = std::move(json.problem);
		return out;
	}
	const double id = json.value->at("requestId").as_number();
	if (id < 1 || id > static_cast<double>(kMaxRequestId)) {
		out.problem = "requestId: not a request number";
		return out;
	}
	out.request_id = static_cast<std::uint32_t>(id);
	if (type == "chain.read") take_request(parse_read_chain(request_fields(*json.value)), out);
	else take_request(parse_cancel_chain(request_fields(*json.value)), out);
	return out;
}

}

int chain_http_status(ChainError error) {
	switch (error) {
		case ChainError::invalid_argument:
		case ChainError::version_unsupported: return 400;
		case ChainError::unauthenticated: return 401;
		case ChainError::forbidden: return 403;
		case ChainError::not_found: return 404;
		case ChainError::conflict:
		case ChainError::cancel_unsupported: return 409;
		case ChainError::gone: return 410;
		case ChainError::limit_exceeded: return 422;
		case ChainError::busy: return 429;
		case ChainError::unavailable: return 503;
	}
	return 503;
}

ChainHttpAnswer chain_http_refusal(int status, const ChainNotice& notice) { return { status, error_body(notice) }; }
ChainHttpAnswer chain_http_refusal(ChainError error) { return chain_http_refusal(chain_http_status(error), chain_notice(error)); }

ChainHttpAnswer chain_http_answer(const ChainOutgoing& frame) {
	if (frame.kind == ServiceFrameKind::error) return chain_http_refusal(frame.error.value_or(ChainError::unavailable));
	return { 200, frame.body };
}

ChainHttpAnswer chain_http_cancel_answer(const CancelChainReply& reply) { return { 200, to_json(reply).dump() }; }

ChainParsed<ReadChainRequest> parse_chain_http_read(std::string_view chain, std::string_view call, std::string_view query) noexcept {
	return read_safely<ReadChainRequest>([&]() -> ChainParsed<ReadChainRequest> {
		std::uint64_t after_seq = 0;
		const bool named = query.starts_with(kAfterSeq);
		const std::string_view digits = named ? query.substr(kAfterSeq.size()) : std::string_view();
		const auto read = std::from_chars(digits.data(), digits.data() + digits.size(), after_seq);
		if (digits.empty() || read.ec != std::errc() || read.ptr != digits.data() + digits.size() || after_seq > static_cast<std::uint64_t>(kMaxInteger)) {
			ChainParsed<ReadChainRequest> out;
			out.problem = "afterSeq: not an integer in range";
			return out;
		}
		Json fields = Json::object();
		fields.set("afterSeq", after_seq);
		return parse_with_path<ReadChainRequest>(std::move(fields), chain, call, parse_read_chain);
	});
}

ChainParsed<CancelChainRequest> parse_chain_http_cancel(std::string_view chain, std::string_view call, std::string_view body) noexcept {
	return read_safely<CancelChainRequest>([&]() -> ChainParsed<CancelChainRequest> {
		ChainParsed<CancelChainRequest> out;
		auto json = parse_chain_json(body);
		if (!json.value) {
			out.problem = std::move(json.problem);
			return out;
		}
		//本文で path と違うチェーンを指させない
		if (!json.value->is_object() || json.value->find("chain") || json.value->find("call")) {
			out.problem = "body: only cancelId and reason";
			return out;
		}
		return parse_with_path<CancelChainRequest>(std::move(*json.value), chain, call, parse_cancel_chain);
	});
}

ChainScreenMessage parse_chain_screen_message(std::string_view text) noexcept {
	try {
		return read_screen_message(text);
	} catch (...) {
		ChainScreenMessage out;
		out.kind = ChainScreenMessage::Kind::broken;
		return out;
	}
}

std::string chain_screen_message(const ChainOutgoing& frame) {
	if (frame.kind == ServiceFrameKind::error) return chain_screen_error(frame.to.request_id, notice_of(frame));
	return wrap_envelope(screen_type(frame.kind), "\"requestId\":" + std::to_string(frame.to.request_id) + ",", frame.body);
}

std::string chain_screen_error(std::uint32_t request_id, const ChainNotice& notice) {
	Json out = screen_head("chain.error", request_id);
	put_notice(out, notice);
	return out.dump();
}

std::string chain_screen_cancel_answer(std::uint32_t request_id, const CancelChainReply& reply) {
	Json out = screen_head("chain.response", request_id);
	out.set("cancel", to_json(reply));
	return out.dump();
}

}
