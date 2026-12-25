// Domain: http-server
#include "fixed_reply.hpp"

#include <exception>
#include <optional>
#include <string>

namespace portus::detail {

namespace {

//送れない見出しがあれば理由を返す (応答を組み立てるときの検査と同じ規則)
std::optional<std::string> invalid_header(const Reply& reply) {
	for (const auto& kv : reply.headers) {
		if (!is_valid_header_name(kv.first) || !is_valid_header_value(kv.second)) return "invalid response header " + kv.first;
	}
	return std::nullopt;
}

}

Reply default_not_found() {
	return text("not found.", 404);
}

Reply default_body_too_large() {
	return text("payload too large.", 413);
}

Reply default_internal_error() {
	return text("internal error.", 500);
}

Reply default_server_busy() {
	return text("server busy.", 503);
}

Reply build_fixed_reply(const HeadReplyBuilder& build, const RequestHead& head, Reply fallback, const Logger& log, std::string_view hook) {
	if (!build) return fallback;
	std::string what;
	try {
		Reply reply = build(head);
		//ここで弾かないと、送る段階で内部エラーの応答に替わる (壊れた not_found が全部 500 になる)
		const std::optional<std::string> bad = invalid_header(reply);
		if (!bad) return reply;
		what = *bad;
	} catch (const std::exception& ex) {
		what = ex.what();
	} catch (...) {
		what = "unknown exception";
	}
	log.error("reply builder failed", Json::object({ { "hook", Json(std::string(hook)) }, { "err", Json(what) } }));
	return fallback;
}

}
