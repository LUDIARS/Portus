// Domain: service-chain
#include <utility>

#include "json_text.hpp"

namespace portus {

using namespace chain_detail;

namespace {

std::optional<ChainLine::Kind> find_line_kind(std::string_view name) {
	if (name == "response") return ChainLine::Kind::response;
	if (name == "push") return ChainLine::Kind::push;
	if (name == "error") return ChainLine::Kind::error;
	return std::nullopt;
}

template <class T>
ChainParsed<T> finish(T value, Problem& problem) {
	ChainParsed<T> out;
	if (problem.empty()) out.value = std::move(value);
	else out.problem = problem.take();
	return out;
}

ChainParsed<ChainLine> read_line(const Json& json) {
	Problem problem;
	ChainLine out;
	const auto kind = find_line_kind(json.at("type").as_string());
	if (!kind) {
		problem.set("type", "not a known name");
		return finish(std::move(out), problem);
	}
	out.kind = *kind;
	if (out.kind == ChainLine::Kind::error) {
		Fields fields(json, "line", { "type", "code", "retryable", "message" }, problem);
		ChainNotice notice;
		notice.code = fields.text("code", refusal_code_valid);
		notice.retryable = fields.boolean("retryable");
		notice.message = fields.text("message", notice_message_valid);
		out.notice = std::move(notice);
		return finish(std::move(out), problem);
	}
	Fields fields(json, "line", { "type", "envelope" }, problem);
	auto envelope = parse_chain_envelope(fields.required("envelope"));
	if (!envelope.value) problem.set("envelope", envelope.problem);
	else out.envelope = std::move(envelope.value);
	return finish(std::move(out), problem);
}

ChainParsed<ChainLineCancel> read_cancel(const Json& json) {
	Problem problem;
	Fields fields(json, "line", { "type", "cancelId", "reason" }, problem);
	if (json.at("type").as_string() != "cancel") problem.set("type", "not cancel");
	ChainLineCancel out;
	out.cancel_id = fields.text("cancelId", chain_id_valid);
	out.reason = fields.text("reason", chain_name_valid);
	return finish(std::move(out), problem);
}

//一行の JSON を読んでから read に渡す
template <class T, class Read>
ChainParsed<T> parse_line_with(std::string_view line, Read read) noexcept {
	return read_safely<T>([&]() -> ChainParsed<T> {
		auto json = parse_chain_json(line);
		if (json.value) return read(*json.value);
		ChainParsed<T> out;
		out.problem = std::move(json.problem);
		return out;
	});
}

}

ChainParsed<ChainLineCancel> parse_chain_line_cancel(std::string_view line) noexcept { return parse_line_with<ChainLineCancel>(line, read_cancel); }
ChainParsed<ChainLine> parse_chain_line(std::string_view line) noexcept { return parse_line_with<ChainLine>(line, read_line); }

std::string chain_line(const ChainOutgoing& frame) {
	if (frame.kind == ServiceFrameKind::error) return chain_line_error(notice_of(frame));
	return wrap_envelope(frame.kind == ServiceFrameKind::push ? "push" : "response", {}, frame.body) + "\n";
}

std::string chain_line_error(const ChainNotice& notice) {
	Json out = Json::object();
	out.set("type", "error");
	put_notice(out, notice);
	return out.dump() + "\n";
}

std::string chain_line_start(const Json& params) { return params.dump() + "\n"; }

std::string chain_line_cancel(const ChainLineCancel& cancel) {
	Json out = Json::object();
	out.set("type", "cancel");
	out.set("cancelId", cancel.cancel_id);
	out.set("reason", cancel.reason);
	return out.dump() + "\n";
}

void ChainLineReader::append(std::string_view chunk) {
	if (failed_) return;
	//取り出した分は、溜まってから一度に捨てる
	if (position_ > 0 && position_ >= buffer_.size() / 2) {
		buffer_.erase(0, position_);
		scanned_ -= position_;
		position_ = 0;
	}
	buffer_.append(chunk);
}

std::optional<std::string> ChainLineReader::next() {
	if (failed_) return std::nullopt;
	const std::size_t end = buffer_.find('\n', scanned_);
	const std::size_t length = (end == std::string::npos ? buffer_.size() : end) - position_;
	//CRLF の \r は、行の長さに数えない
	if (length > max_bytes_ + 1 || (length == max_bytes_ + 1 && buffer_[position_ + length - 1] != '\r')) {
		failed_ = true;
		buffer_.clear();
		return std::nullopt;
	}
	if (end == std::string::npos) {
		scanned_ = buffer_.size();
		return std::nullopt;
	}
	std::string line = buffer_.substr(position_, length);
	if (!line.empty() && line.back() == '\r') line.pop_back();
	position_ = end + 1;
	scanned_ = position_;
	return line;
}

}
