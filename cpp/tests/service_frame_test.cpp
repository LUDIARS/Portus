// Domain: service-chain
#include "portus/service_frame.hpp"

#include <string>

#include "portus/cbor.hpp"
#include "test.hpp"

using portus::ServiceErrorView;
using portus::ServiceFrameKind;
using portus::ServiceFrameReader;
using portus::ServiceRequestView;

static std::string bytes(std::initializer_list<int> values) {
	std::string out;
	for (const int value : values) out.push_back(static_cast<char>(value));
	return out;
}

//仕様の例の 36 バイト (service-transport.md「例」)
static std::string example_request() {
	return bytes({ 0, 0, 0, 0x20, 1, 0, 0, 0, 7, 1, 1, 0, 1, 0, 3 }) + "SVC" + bytes({ 0, 0, 0xa1, 0x69 }) + "projectId" + bytes({ 0x64 }) + "demo";
}

TEST(service_frame_example_request, "service_frame: 仕様の例の request を読み書きする") {
	CHECK_EQ(example_request().size(), 36u);
	ServiceFrameReader reader;
	reader.append(example_request());
	const auto frame = reader.next();
	CHECK(frame.has_value());
	CHECK_EQ(frame->kind, ServiceFrameKind::request);
	CHECK_EQ(frame->request_id, 7u);
	const auto request = portus::decode_service_request(frame->body);
	CHECK(request.has_value());
	CHECK_EQ(request->operation, 0x0101);
	CHECK_EQ(request->contract_version, 1);
	CHECK_EQ(request->service_auth, "SVC");
	CHECK(request->subject_auth.empty());
	CHECK_EQ(portus::cbor_decode(request->params).value->at("projectId").as_string(), "demo");
	const auto body = portus::encode_service_request(*request);
	CHECK_EQ(portus::encode_service_frame(ServiceFrameKind::request, 7, *body).value(), example_request());
	CHECK(!reader.next().has_value());
	CHECK_EQ(reader.buffered(), 0u);
}

TEST(service_frame_example_error, "service_frame: 仕様の例の error を読み書きする") {
	const std::string wire = bytes({ 0, 0, 0, 0x15, 3, 0, 0, 0, 7, 0, 1, 0, 0, 0x0a }) + "bad params" + bytes({ 0x80 });
	const std::string body = portus::encode_service_error(ServiceErrorView{ 1, false, "bad params", {} });
	CHECK_EQ(portus::encode_service_frame(ServiceFrameKind::error, 7, body).value(), wire);
	const auto error = portus::decode_service_error(body);
	CHECK(error && error->code == 1 && !error->retryable && error->message == "bad params" && error->diagnostics == "\x80");
}

TEST(service_frame_chunks, "service_frame: 塊の切れ目によらずフレームを取り出す") {
	const std::string wire = example_request() + *portus::encode_service_frame(ServiceFrameKind::ping, 3, "") + *portus::encode_service_frame(ServiceFrameKind::push, 12, "\xa0");
	for (std::size_t step = 1; step <= wire.size(); ++step) {
		ServiceFrameReader reader;
		std::vector<ServiceFrameKind> kinds;
		for (std::size_t at = 0; at < wire.size(); at += step) {
			reader.append(std::string_view(wire).substr(at, step));
			while (const auto frame = reader.next()) kinds.push_back(frame->kind);
		}
		CHECK(!reader.failed());
		CHECK(kinds == (std::vector<ServiceFrameKind>{ ServiceFrameKind::request, ServiceFrameKind::ping, ServiceFrameKind::push }));
	}
}

TEST(service_frame_rejects_bad_header, "service_frame: length が範囲の外・未知の kind は body を待たずに失敗する") {
	const std::string cases[] = {
		bytes({ 0, 0, 0, 4 }),
		bytes({ 0, 0, 0, 0 }),
		bytes({ 0, 0, 1, 1 }),	//上限 256 を 1 超える
		bytes({ 0, 0, 0, 5, 0 }),
		bytes({ 0, 0, 0, 5, 7 }),
	};
	for (const std::string& wire : cases) {
		ServiceFrameReader reader(256);
		reader.append(wire);
		CHECK(!reader.next().has_value());
		CHECK(reader.failed());
		reader.append(example_request());
		CHECK(!reader.next().has_value());
	}
	ServiceFrameReader reader(256);
	reader.append(bytes({ 0, 0, 1, 0, 2, 0, 0, 0, 1 }) + std::string(251, 'x'));
	const auto frame = reader.next();
	CHECK(frame && frame->body.size() == 251);
}

TEST(service_frame_rejects_bad_body, "service_frame: 残りを超える長さの field を拒否する") {
	CHECK(!portus::decode_service_request("").has_value());
	CHECK(!portus::decode_service_request(bytes({ 1, 1, 0, 1, 0 })).has_value());
	CHECK(!portus::decode_service_request(bytes({ 1, 1, 0, 1, 0, 9, 'S', 'V' })).has_value());
	CHECK(!portus::decode_service_request(bytes({ 1, 1, 0, 1, 0, 1, 'S', 0, 2, 'a' })).has_value());
	const auto no_auth = portus::decode_service_request(bytes({ 1, 1, 0, 1, 0, 0, 0, 0 }));
	CHECK(no_auth && no_auth->service_auth.empty() && no_auth->params.empty());
	CHECK(!portus::encode_service_request(ServiceRequestView{ 1, 1, std::string(65536, 'a'), {}, {} }).has_value());

	CHECK(!portus::decode_service_error(bytes({ 0, 1, 0, 0, 5, 'a' })).has_value());
	CHECK(!portus::decode_service_error(bytes({ 0, 1, 0, 0, 1, 0xff })).has_value());
	const auto flags = portus::decode_service_error(bytes({ 0, 1, 0xfe, 0, 0, 0x80 }));
	CHECK(flags && !flags->retryable);
	const auto retry = portus::decode_service_error(bytes({ 0, 1, 0xff, 0, 0, 0x80 }));
	CHECK(retry && retry->retryable);
}

TEST(service_frame_error_message, "service_frame: 長い説明は文字の切れ目で切る") {
	std::string text;
	while (text.size() < 1200) text += "あ";
	const std::string body = portus::encode_service_error(ServiceErrorView{ 2, true, text, {} });
	const auto error = portus::decode_service_error(body);
	CHECK(error && error->message.size() == 1023);
}
