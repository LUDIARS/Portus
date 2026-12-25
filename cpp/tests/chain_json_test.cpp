// Domain: service-chain
//チェーンを JSON で運ぶ形 (画面の HTTPS と WebSocket、子プロセス)
#include <map>
#include <string>
#include <variant>
#include <vector>

#include "portus/chain_call.hpp"
#include "portus/chain_json.hpp"
#include "test.hpp"

using portus::ChainAdmission;
using portus::ChainCall;
using portus::ChainDestination;
using portus::ChainEncoding;
using portus::ChainError;
using portus::ChainHost;
using portus::ChainHostOptions;
using portus::ChainHostOutput;
using portus::ChainKey;
using portus::ChainLine;
using portus::ChainLineReader;
using portus::ChainNotice;
using portus::ChainOperation;
using portus::ChainPeer;
using portus::ChainScreenMessage;
using portus::ChainState;
using portus::Json;

namespace {

const std::string kStart = R"({"projectId":"demo","ctx":{"chain":"c-1","call":"1","unitLimit":256}})";
const ChainPeer kScreen{ "browser", "user-1" };
const ChainKey kKey{ "browser", "c-1", "1" };
constexpr std::uint64_t kHttps = 1;
constexpr std::uint64_t kSocket = 2;

ChainOperation operation() {
	ChainOperation out;
	out.operation = 0x7003;
	out.root_name = "scene-structure";
	out.timeout_ms = 60000;
	out.read_only = true;
	out.cancellable = true;
	return out;
}

ChainHostOptions options() {
	ChainHostOptions out;
	out.max_body_bytes = portus::kChainJsonMaxEnvelopeBytes;
	return out;
}

ChainAdmission start(ChainHost& host, const ChainDestination& from, std::int64_t now, ChainHostOutput& out) {
	const auto request = portus::parse_chain_start(kStart);
	CHECK_EQ(request.problem, "");
	const auto digest = portus::chain_request_digest(0x7003, 1, request.value->params);
	return host.accept(kScreen, operation(), request.value->context, digest, from, now, out);
}

//根だけのチェーンを成功で終える
void complete(ChainHost& host, std::int64_t now, ChainHostOutput& out) {
	auto* tree = host.tree(kKey);
	Json data = Json::object();
	data.set("scenes", 5);
	CHECK(tree->set_data(data, now) == portus::ChainChange::ok);
	CHECK(tree->finish("1", now) == portus::ChainChange::ok);
	host.flush(kKey, now, out);
}

std::string problem_of(const std::string& text) { return portus::parse_chain_json(text).problem; }

std::vector<std::string> lines_of(ChainLineReader& reader) {
	std::vector<std::string> out;
	while (const auto line = reader.next()) out.push_back(*line);
	return out;
}

}

TEST(chain_json_range, "chain json: CBOR と同じ範囲の JSON だけを受ける") {
	CHECK_EQ(problem_of(R"({"a":[1,-9007199254740991,true,null,"x:\":y"],"b":{"a":1}})"), "");
	const std::vector<std::string> refused = {
		"", "{", "{}{}", R"({"a":1.5})", R"({"a":9007199254740992})", R"({"a":1e400})",
		R"({"a":1,"a":2})", R"({"a":{"b":1,"\u0062":2}})",	//エスケープで書いた同じ key
		R"({"a":"\ud800"})",
	};
	for (const auto& text : refused) CHECK(!problem_of(text).empty());
	CHECK_EQ(problem_of(std::string(17, '[') + std::string(17, ']')), "");
	CHECK(!problem_of(std::string(18, '[') + std::string(18, ']')).empty());
	CHECK_EQ(portus::parse_chain_json("[1]", 3).problem, "");
	CHECK_EQ(portus::parse_chain_json("[1]", 2).problem, "too large");
	//理由に、相手の値を写さない
	CHECK(problem_of(R"({"secret-key":1,"secret-key":2})").find("secret") == std::string::npos);
}

TEST(chain_json_start, "chain json: 始める要求は ctx が要る") {
	CHECK(portus::parse_chain_start(kStart).value.has_value());
	CHECK_EQ(portus::parse_chain_start(kStart).value->context.chain, "c-1");
	CHECK(!portus::parse_chain_start(R"({"projectId":"demo"})").value);
	CHECK(!portus::parse_chain_start("[]").value);
	CHECK(!portus::parse_chain_start(R"({"ctx":{"chain":"c-1","call":"1","unitLimit":0}})").value);
}

TEST(chain_json_http_status, "chain json: error を HTTP の状態へ写す") {
	const std::map<ChainError, int> expected = {
		{ ChainError::invalid_argument, 400 }, { ChainError::version_unsupported, 400 }, { ChainError::unauthenticated, 401 },
		{ ChainError::forbidden, 403 }, { ChainError::not_found, 404 }, { ChainError::conflict, 409 }, { ChainError::cancel_unsupported, 409 },
		{ ChainError::gone, 410 }, { ChainError::limit_exceeded, 422 }, { ChainError::busy, 429 }, { ChainError::unavailable, 503 },
	};
	for (const auto& [error, status] : expected) CHECK_EQ(portus::chain_http_status(error), status);
	const auto answer = portus::chain_http_refusal(ChainError::busy);
	CHECK_EQ(answer.status, 429);
	CHECK_EQ(answer.body, R"({"error":{"code":"CHAIN_BUSY","retryable":true,"message":"CHAIN_BUSY"}})");
	const auto own = portus::chain_http_refusal(409, { "SCENE_LOCKED", false, "編集中です" });
	CHECK_EQ(own.body, R"({"error":{"code":"SCENE_LOCKED","retryable":false,"message":"編集中です"}})");
}

TEST(chain_json_http_paths, "chain json: ReadChain と CancelChain を path から読む") {
	CHECK_EQ(portus::parse_chain_http_read("c-1", "1.2", "afterSeq=7").value->after_seq, 7u);
	for (const char* query : { "", "afterSeq=", "afterSeq=-1", "afterSeq=1x", "afterSeq=1&x=2", "x=1", "afterSeq=9007199254740992", "afterSeq=99999999999999999999" })
		CHECK(!portus::parse_chain_http_read("c-1", "1", query).value);
	CHECK(!portus::parse_chain_http_read("..", "1", "afterSeq=0").value);
	CHECK(!portus::parse_chain_http_read("c-1", "2", "afterSeq=0").value);

	const auto cancel = portus::parse_chain_http_cancel("c-1", "1", R"({"cancelId":"x-1","reason":"user-closed"})");
	CHECK_EQ(cancel.value->chain, "c-1");
	CHECK_EQ(cancel.value->cancel_id, "x-1");
	CHECK(!portus::parse_chain_http_cancel("c-1", "1", R"({"cancelId":"x-1","reason":"a","chain":"c-2"})").value);
	CHECK(!portus::parse_chain_http_cancel("c-1", "1", R"({"cancelId":"x-1"})").value);
	CHECK(!portus::parse_chain_http_cancel("c-1", "1", "[]").value);
}

TEST(chain_json_screen_messages, "chain json: 画面から受けるのは chain.read と chain.cancel だけ") {
	using Kind = ChainScreenMessage::Kind;
	const auto read = portus::parse_chain_screen_message(R"({"type":"chain.read","requestId":3,"chain":"c-1","call":"1","afterSeq":4})");
	CHECK(read.kind == Kind::request);
	CHECK_EQ(read.request_id, 3u);
	CHECK_EQ(std::get<portus::ReadChainRequest>(read.request).after_seq, 4u);
	const auto cancel = portus::parse_chain_screen_message(R"({"type":"chain.cancel","requestId":4294967295,"chain":"c-1","call":"1","cancelId":"x","reason":"a"})");
	CHECK(cancel.kind == Kind::request);
	CHECK_EQ(cancel.request_id, 4294967295u);
	CHECK(std::holds_alternative<portus::CancelChainRequest>(cancel.request));

	for (const char* text : { "hello", "", "[1]", R"({"type":"cursor","x":1.5})", R"({"type":7})", "{}" })
		CHECK(portus::parse_chain_screen_message(text).kind == Kind::other);
	for (const char* text : { R"({"type":"chain.request","requestId":1,"operation":"a","params":{}})", R"({"type":"chain.push","requestId":1,"envelope":{}})",
			 R"({"type":"chain.read","chain":"c-1","call":"1","afterSeq":4})", R"({"type":"chain.read","requestId":0,"chain":"c-1","call":"1","afterSeq":4})",
			 R"({"type":"chain.read","requestId":4294967296,"chain":"c-1","call":"1","afterSeq":4})", R"({"type":"chain.read","requestId":1,"requestId":2})" })
		CHECK(portus::parse_chain_screen_message(text).kind == Kind::broken);
	const auto refused = portus::parse_chain_screen_message(R"({"type":"chain.read","requestId":5,"chain":"c-1","call":"1"})");
	CHECK(refused.kind == Kind::refused);
	CHECK_EQ(refused.request_id, 5u);
	CHECK_EQ(portus::chain_screen_error(5, portus::chain_notice(ChainError::invalid_argument)),
		R"({"type":"chain.error","requestId":5,"code":"CHAIN_INVALID_ARGUMENT","retryable":false,"message":"CHAIN_INVALID_ARGUMENT"})");
	CHECK_EQ(portus::chain_screen_cancel_answer(6, { portus::CancelDisposition::requested, ChainState::pending, 3 }),
		R"({"type":"chain.response","requestId":6,"cancel":{"disposition":"requested","chainState":"pending","seq":3}})");
}

TEST(chain_json_screen_flow, "chain json: 画面が HTTPS で始め、WebSocket で続きを受ける") {
	ChainHost host(options());
	ChainHostOutput out;
	const ChainDestination https{ kHttps, 1, ChainEncoding::json, true };
	CHECK(start(host, https, 0, out).kind == ChainAdmission::Kind::started);
	CHECK(host.tree(kKey)->start("1", 0) == portus::ChainChange::ok);
	host.flush(kKey, 0, out);
	host.poll(1000, out);
	CHECK_EQ(out.frames.size(), 1u);
	const auto answer = portus::chain_http_answer(out.frames[0]);
	CHECK_EQ(answer.status, 200);
	const auto first = portus::parse_chain_envelope(*portus::parse_chain_json(answer.body).value);
	CHECK(first.value->state == ChainState::pending);
	out = {};

	const std::string text = R"({"type":"chain.read","requestId":9,"chain":"c-1","call":"1","afterSeq":)" + std::to_string(first.value->seq) + "}";
	const auto message = portus::parse_chain_screen_message(text);
	const ChainDestination socket{ kSocket, message.request_id, ChainEncoding::json, false };
	CHECK(!host.read(kScreen, std::get<portus::ReadChainRequest>(message.request), socket, 1100, out));
	CHECK_EQ(out.frames.size(), 1u);
	const Json response = Json::parse(portus::chain_screen_message(out.frames[0]));
	CHECK_EQ(response.at("type").as_string(), "chain.response");
	CHECK_EQ(response.at("requestId").as_number(), 9);
	CHECK(portus::parse_chain_envelope(response.at("envelope")).value.has_value());
	out = {};

	complete(host, 2000, out);
	CHECK_EQ(out.frames.size(), 1u);
	const Json push = Json::parse(portus::chain_screen_message(out.frames[0]));
	CHECK_EQ(push.at("type").as_string(), "chain.push");
	const auto last = portus::parse_chain_envelope(push.at("envelope"));
	CHECK(last.value->state == ChainState::succeeded);
	CHECK_EQ(last.value->data->at("scenes").as_number(), 5);
}

TEST(chain_json_other_user, "chain json: ほかの利用者のチェーンは 404 になる") {
	ChainHost host(options());
	ChainHostOutput out;
	CHECK(start(host, { kHttps, 1, ChainEncoding::json, true }, 0, out).kind == ChainAdmission::Kind::started);
	const auto request = portus::parse_chain_http_read("c-1", "1", "afterSeq=0");
	const auto error = host.read({ "browser", "user-2" }, *request.value, { kHttps, 2, ChainEncoding::json, true }, 1, out);
	CHECK(error.has_value());
	CHECK_EQ(portus::chain_http_refusal(*error).status, 404);
}

TEST(chain_json_message_size, "chain json: 封筒を包んでも、メッセージの上限に収まる") {
	portus::ChainOutgoing frame;
	frame.kind = portus::ServiceFrameKind::response;
	frame.to.request_id = 4294967295u;
	frame.body = std::string(portus::kChainJsonMaxEnvelopeBytes, 'x');
	CHECK(portus::chain_screen_message(frame).size() <= portus::kChainJsonMaxBytes);
	CHECK(portus::chain_line(frame).size() <= portus::kChainJsonMaxBytes);
}

TEST(chain_json_line_flow, "chain json: 子プロセスが応答と push を一行ずつ書き、起動した側が木に重ねる") {
	ChainHost host(options());
	ChainHostOutput out;
	std::string written;
	const auto write = [&] {
		for (const auto& frame : out.frames) written += portus::chain_line(frame);
		out = {};
	};
	CHECK(start(host, { kSocket, 1, ChainEncoding::json, false }, 0, out).kind == ChainAdmission::Kind::started);
	CHECK(host.tree(kKey)->start("1", 0) == portus::ChainChange::ok);
	host.flush(kKey, 0, out);
	host.poll(1000, out);
	write();
	complete(host, 2000, out);
	write();

	const auto request = portus::parse_chain_start(portus::chain_line_start(Json::parse(kStart)));
	ChainCall call(request.value->context, {}, 0);
	ChainLineReader reader;
	std::vector<ChainLine::Kind> kinds;
	for (const char c : written) {
		reader.append(std::string_view(&c, 1));
		for (const auto& line : lines_of(reader)) {
			const auto parsed = portus::parse_chain_line(line);
			CHECK_EQ(parsed.problem, "");
			kinds.push_back(parsed.value->kind);
			CHECK(call.apply(*parsed.value->envelope, 0) == ChainCall::Applied::advanced);
		}
	}
	CHECK(kinds == (std::vector<ChainLine::Kind>{ ChainLine::Kind::response, ChainLine::Kind::push }));
	CHECK(call.finished());
	CHECK(!reader.partial());
}

TEST(chain_json_lines, "chain json: 子プロセスの error と取消の行") {
	const ChainNotice notice{ "BAD_INPUT", false, "一行目\n二行目" };
	const std::string line = portus::chain_line_error(notice);
	CHECK_EQ(line.find('\n'), line.size() - 1);
	CHECK(*portus::parse_chain_line(line).value->notice == notice);
	const portus::ChainLineCancel cancel{ "x-1", "user-closed" };
	CHECK(*portus::parse_chain_line_cancel(portus::chain_line_cancel(cancel)).value == cancel);
	for (const char* text : { "", "progress 10%", R"({"type":"log"})", R"({"type":"response"})", R"({"type":"push","envelope":{}})",
			 R"({"type":"error","code":"","retryable":false,"message":""})", R"({"type":"error","code":"A","retryable":false,"message":"","x":1})" })
		CHECK(!portus::parse_chain_line(text).value);
	CHECK(!portus::parse_chain_line_cancel(R"({"type":"stop","cancelId":"x","reason":"a"})").value);

	const std::string long_text(2000, 'x');
	CHECK_EQ(portus::parse_chain_line(portus::chain_line_error({ "A", false, long_text })).value->notice->message.size(), 1024u);
}

TEST(chain_json_line_reader, "chain json: 行の切れ目と長さの上限") {
	ChainLineReader reader(4);
	reader.append("ab\r\n\nabcd\nab");
	CHECK(lines_of(reader) == (std::vector<std::string>{ "ab", "", "abcd" }));
	CHECK(reader.partial());
	reader.append("cd\r");
	CHECK(lines_of(reader).empty());
	CHECK(!reader.failed());
	reader.append("\nx");
	CHECK(lines_of(reader) == (std::vector<std::string>{ "abcd" }));
	reader.append("yyyy");
	CHECK(lines_of(reader).empty());
	CHECK(reader.failed());
	reader.append("\nok\n");
	CHECK(lines_of(reader).empty());
}
