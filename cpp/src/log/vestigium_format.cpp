// Domain: observability
//Vestigium の 1 行 (DESIGN.md §2.2) の組み立て
#include "portus/vestigium.hpp"

#include <lorica/checked_size.hpp>

#include <stdexcept>
#include <string>

namespace portus {

const char* vestigium_channel_name(VestigiumChannel channel) {
	switch (channel) {
	case VestigiumChannel::App: return "app";
	case VestigiumChannel::Stdout: return "stdout";
	case VestigiumChannel::Stderr: return "stderr";
	case VestigiumChannel::Llm: return "llm";
	}
	return "app";
}

VestigiumChannel vestigium_channel_for(LogLevel level, bool capture_console) {
	if (capture_console && level >= LogLevel::Warn) return VestigiumChannel::Stderr;
	return VestigiumChannel::App;
}

std::string format_vestigium_line(const LogRecord& rec, std::int64_t ts, std::string_view service, VestigiumChannel channel, long pid) {
	const std::string head = "{\"ts\":" + std::to_string(ts) + ",\"level\":" + json_quote(level_name(rec.level))
		+ ",\"service\":" + json_quote(service) + ",\"channel\":" + json_quote(vestigium_channel_name(channel)) + ",\"msg\":";
	const std::string msg = json_quote(truncate_vestigium_message(rec.msg));
	const std::string pid_part = ",\"pid\":" + std::to_string(pid);
	const bool has_ctx = rec.fields.is_object() && !rec.fields.members().empty();
	const std::string ctx = has_ctx ? ",\"ctx\":" + rec.fields.dump() : std::string();
	constexpr std::string_view kTail = "}\n";

	std::optional<std::size_t> size = lorica::checked_add(head.size(), msg.size());
	if (size) size = lorica::checked_add(*size, pid_part.size());
	if (size) size = lorica::checked_add(*size, ctx.size());
	if (size) size = lorica::checked_add(*size, kTail.size());
	if (!size) throw std::length_error("vestigium line too long");

	std::string out;
	out.reserve(*size);
	out.append(head).append(msg).append(pid_part).append(ctx).append(kTail);
	return out;
}

}
