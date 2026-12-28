// Domain: service-chain
#include "portus/service_frame.hpp"

#include <chrono>
#include <string>
#include <vector>

#include "portus/cbor.hpp"
#include "test.hpp"

using portus::ServiceErrorView;
using portus::ServiceFrame;
using portus::ServiceFrameKind;
using portus::ServiceFramePeekStatus;
using portus::ServiceFrameReader;
using portus::ServiceFrameReassembler;
using portus::ServiceGoawayView;
using portus::ServiceRequestView;

using namespace std::chrono_literals;

static std::string bytes(std::initializer_list<int> values) {
	std::string out;
	for (const int value : values) out.push_back(static_cast<char>(value));
	return out;
}

//論理メッセージ 1 つを、読み終えた物理フレームの列にする
static std::vector<ServiceFrame> chunks_of(ServiceFrameKind kind, std::uint16_t id, std::size_t body, std::size_t budget = portus::kServiceBudgetIpv6Min) {
	const auto wires = portus::encode_service_message(kind, id, std::string(body, 'a'), true, budget);
	std::vector<ServiceFrame> out;
	ServiceFrameReader reader;
	for (const std::string& wire : wires.value()) {
		reader.append(wire);
		out.push_back(reader.next().value());
	}
	return out;
}

//仕様の例の 32 バイト (service-transport.md「例」、wire v4、CRC-8/AUTOSAR)
static std::string example_request() {
	return bytes({ 0x1f, 0x41, 0x00, 0x07, 0x01, 0x01, 0x00, 0x01, 0x00, 0x03 }) + "SVC" +
		bytes({ 0x00, 0x00, 0xa1, 0x69 }) + "projectId" + bytes({ 0x64 }) + "demo" + bytes({ 0x32 });
}

TEST(service_frame_crc_checks, "service_frame: CRC-8/AUTOSAR と CRC-32C の標準検証値が一致する") {
	CHECK_EQ(portus::crc8_autosar("123456789"), std::uint8_t{ 0xDF });
	CHECK_EQ(portus::crc32c("123456789"), std::uint32_t{ 0xE3069283u });
	//init=0xFF, xorout=0xFF のため先頭ゼロ前置で CRC が変わり、オールゼロが通らない
	const std::string ping_raw = bytes({ 0x04, 0x04, 0x00, 0x07 });
	CHECK_EQ(portus::crc8_autosar(ping_raw), std::uint8_t{ 0x6D });
	CHECK(portus::crc8_autosar(bytes({ 0x00, 0x00, 0x00 }) + ping_raw) != std::uint8_t{ 0x6D });
	CHECK(portus::crc8_autosar(bytes({ 0x00, 0x00, 0x00, 0x00 })) != std::uint8_t{ 0x00 });
	//長いデータでの CRC-32C 分割更新と一括計算の一致
	std::string big(32767, '\0');
	for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>((i * 37 + 11) & 0xFF);
	const std::uint32_t whole = portus::crc32c(big);
	std::uint32_t acc = 0xFFFFFFFFu;
	acc = portus::crc32c_update(acc, std::string_view(big).substr(0, 13));
	acc = portus::crc32c_update(acc, std::string_view(big).substr(13, 1024));
	acc = portus::crc32c_update(acc, std::string_view(big).substr(1037));
	CHECK_EQ(acc ^ 0xFFFFFFFFu, whole);
}

TEST(service_frame_example_request, "service_frame: 仕様の例の request (32B) を読み書きする") {
	CHECK_EQ(example_request().size(), 32u);
	ServiceFrameReader reader;
	reader.append(example_request());
	const auto frame = reader.next();
	CHECK(frame.has_value());
	CHECK_EQ(frame->kind, ServiceFrameKind::request);
	CHECK_EQ(frame->request_id, 7u);
	CHECK(frame->end_stream);
	CHECK(!frame->chunked);
	const auto request = portus::decode_service_request(frame->body);
	CHECK(request.has_value());
	CHECK_EQ(request->operation, 0x0101);
	CHECK_EQ(request->contract_version, 1);
	CHECK_EQ(request->service_auth, "SVC");
	CHECK(request->subject_auth.empty());
	CHECK_EQ(portus::cbor_decode(request->params).value->at("projectId").as_string(), "demo");
	const auto body = portus::encode_service_request(*request);
	CHECK_EQ(portus::encode_service_frame(ServiceFrameKind::request, 7, *body, true).value(), example_request());
	CHECK(!reader.next().has_value());
	CHECK_EQ(reader.buffered(), 0u);
}

TEST(service_frame_vectors, "service_frame: error / ping / pong / goaway / 123B / 124B / chunk ベクターが一致する") {
	//error 21B
	const std::string err_wire = bytes({ 0x14, 0x43, 0x00, 0x07, 0x00, 0x01, 0x00, 0x00, 0x0a }) +
		"bad params" + bytes({ 0x80, 0xda });
	const std::string err_body = portus::encode_service_error(ServiceErrorView{ 1, false, "bad params", {} });
	CHECK_EQ(portus::encode_service_frame(ServiceFrameKind::error, 7, err_body, true).value(), err_wire);

	//ping / pong 5B
	const std::string ping_wire = bytes({ 0x04, 0x04, 0x00, 0x07, 0x6d });
	const std::string pong_wire = bytes({ 0x04, 0x05, 0x00, 0x07, 0x63 });
	CHECK_EQ(portus::encode_service_frame(ServiceFrameKind::ping, 7, "", false).value(), ping_wire);
	CHECK_EQ(portus::encode_service_frame(ServiceFrameKind::pong, 7, "", false).value(), pong_wire);

	//goaway 9B
	const std::string goaway_wire = bytes({ 0x08, 0x47, 0x00, 0x00, 0x00, 0x2a, 0x00, 0x01, 0x57 });
	const std::string goaway_body = portus::encode_service_goaway(ServiceGoawayView{ 42, 1 });
	CHECK_EQ(portus::encode_service_frame(ServiceFrameKind::goaway, 0, goaway_body, true).value(), goaway_wire);
	const auto parsed_ga = portus::decode_service_goaway(goaway_body);
	CHECK(parsed_ga && parsed_ga->last_accepted_id == 42 && parsed_ga->reason_code == 1);

	//123B (128B frame) vs 124B (130B frame) — 129B 空白の確認
	const std::string f123 = portus::encode_service_frame(ServiceFrameKind::response, 7, std::string(123, 'A'), true).value();
	const std::string f124 = portus::encode_service_frame(ServiceFrameKind::response, 7, std::string(124, 'A'), true).value();
	CHECK_EQ(f123.size(), 128u);
	CHECK_EQ(static_cast<std::uint8_t>(f123[0]), std::uint8_t{ 0x7f });
	CHECK_EQ(static_cast<std::uint8_t>(f123.back()), std::uint8_t{ 0xd2 });
	CHECK_EQ(f124.size(), 130u);
	CHECK_EQ(static_cast<std::uint8_t>(f124[0]), std::uint8_t{ 0x80 });
	CHECK_EQ(static_cast<std::uint8_t>(f124[1]), std::uint8_t{ 0x80 });
	CHECK_EQ(static_cast<std::uint8_t>(f124.back()), std::uint8_t{ 0x3e });

	//budget=129B の最大容量式
	CHECK_EQ(portus::service_frame_max_normal_body(128), 123u);
	CHECK_EQ(portus::service_frame_max_normal_body(129), 123u);
	CHECK_EQ(portus::service_frame_max_normal_body(130), 124u);
	CHECK_EQ(portus::service_frame_max_chunk_fragment(128), 119u);
	CHECK_EQ(portus::service_frame_max_chunk_fragment(129), 119u);
	CHECK_EQ(portus::service_frame_max_chunk_fragment(130), 120u);

	//chunk1 32767B + chunk2 14B
	const std::string c1 = portus::encode_service_chunk(ServiceFrameKind::request, 7, 7, 8, std::string(32757, 'A'), true).value();
	const std::string c2 = portus::encode_service_chunk(ServiceFrameKind::request, 8, 7, 0, "BBBBB", true).value();
	CHECK_EQ(c1.size(), 32767u);
	CHECK_EQ(static_cast<std::uint8_t>(c1[0]), std::uint8_t{ 0xff });
	CHECK_EQ(static_cast<std::uint8_t>(c1[1]), std::uint8_t{ 0xfd });
	CHECK_EQ(static_cast<std::uint8_t>(c1[2]), std::uint8_t{ 0xc1 });
	CHECK_EQ(static_cast<std::uint8_t>(c1.back()), std::uint8_t{ 0x5b });
	CHECK_EQ(c2.size(), 14u);
	CHECK_EQ(static_cast<std::uint8_t>(c2[0]), std::uint8_t{ 0x0d });
	CHECK_EQ(static_cast<std::uint8_t>(c2.back()), std::uint8_t{ 0xaa });
}

TEST(service_frame_split_reads, "service_frame: 1B 刻みの分割読み込みで複数フレームを取り出せる") {
	const std::string wire = example_request() +
		*portus::encode_service_frame(ServiceFrameKind::ping, 3, "", false) +
		*portus::encode_service_frame(ServiceFrameKind::push, 12, "\xa0", false) +
		*portus::encode_service_frame(ServiceFrameKind::goaway, 0, portus::encode_service_goaway({ 12, 0 }), true);
	for (std::size_t step = 1; step <= wire.size(); ++step) {
		ServiceFrameReader reader;
		std::vector<ServiceFrameKind> kinds;
		for (std::size_t at = 0; at < wire.size(); at += step) {
			reader.append(std::string_view(wire).substr(at, step));
			while (const auto frame = reader.next()) kinds.push_back(frame->kind);
		}
		CHECK(!reader.failed());
		CHECK(kinds == (std::vector<ServiceFrameKind>{
			ServiceFrameKind::request, ServiceFrameKind::ping, ServiceFrameKind::push, ServiceFrameKind::goaway }));
	}
}

TEST(service_frame_rejects_bad_headers_and_crc, "service_frame: 非正規 var15・境界超過・予約 bit・最小長違反・CRC 破損を拒否する") {
	const std::string cases[] = {
		bytes({ 0x00 }),						//L=0
		bytes({ 0x03 }),						//L=3 (<4)
		bytes({ 0x80, 0x04 }),					//非正規 2B (L=4)
		bytes({ 0x80, 0x7f }),					//非正規 2B (L=127)
		bytes({ 0xff, 0xfe }),					//上限超過 (32768B)
		bytes({ 0xff, 0xff }),					//上限超過 (32769B)
		bytes({ 0x04, 0x00, 0x00, 0x01 }),		//未知 base_kind=0
		bytes({ 0x04, 0x08, 0x00, 0x01 }),		//未知 base_kind=8
		bytes({ 0x04, 0x14, 0x00, 0x01 }),		//予約 bit4=1
		bytes({ 0x04, 0x24, 0x00, 0x01 }),		//予約 bit5=1
		bytes({ 0x04, 0x44, 0x00, 0x01 }),		//ping に END_STREAM=1
		bytes({ 0x05, 0x04, 0x00, 0x01 }),		//ping に body あり (L=5)
		bytes({ 0x04, 0x04, 0x00, 0x00 }),		//ping の requestId=0
		bytes({ 0x08, 0x47, 0x00, 0x01 }),		//goaway の requestId!=0
		bytes({ 0x07, 0x47, 0x00, 0x00 }),		//goaway の L!=8
		bytes({ 0x0c, 0x41, 0x00, 0x01 }),		//非チャンク request L=12 (<13)
		bytes({ 0x0d, 0x01, 0x00, 0x01 }),		//request に END_STREAM=0
		bytes({ 0x09, 0x43, 0x00, 0x01 }),		//非チャンク error L=9 (<10)
		bytes({ 0x07, 0xc1, 0x00, 0x01 }),		//チャンク L=7 (<9 アンダーフロー反例)
		bytes({ 0x08, 0xc1, 0x00, 0x01 }),		//空チャンク L=8 (<9)
	};
	for (const std::string& wire : cases) {
		ServiceFrameReader reader;
		reader.append(wire);
		CHECK(!reader.next().has_value());
		CHECK(reader.failed());
		reader.append(example_request());
		CHECK(!reader.next().has_value());
	}
	//CRC 1bit 破損
	std::string bad_crc = example_request();
	bad_crc.back() = static_cast<char>(static_cast<std::uint8_t>(bad_crc.back()) ^ 0x01u);
	ServiceFrameReader crc_reader;
	crc_reader.append(bad_crc);
	CHECK(!crc_reader.next().has_value());
	CHECK(crc_reader.failed());

	//peek_service_frame_wire_size の境界確認
	CHECK_EQ(portus::peek_service_frame_wire_size("").status, ServiceFramePeekStatus::incomplete);
	CHECK_EQ(portus::peek_service_frame_wire_size(bytes({ 0x80 })).status, ServiceFramePeekStatus::incomplete);
	CHECK_EQ(portus::peek_service_frame_wire_size(bytes({ 0x80, 0x7f })).status, ServiceFramePeekStatus::invalid);
	CHECK_EQ(portus::peek_service_frame_wire_size(bytes({ 0xff, 0xfe })).status, ServiceFramePeekStatus::invalid);
	const auto ok_peek = portus::peek_service_frame_wire_size(bytes({ 0xff, 0xfd }));
	CHECK(ok_peek.status == ServiceFramePeekStatus::ok && ok_peek.wire_bytes == 32767u);
}

TEST(service_frame_chunk_and_reassembly, "service_frame: チャンク分割・インターリーブ・再構築・1MiB 転送が成立する") {
	//1MiB 論理メッセージを 1152B 予算で分割し、別キーの短い制御フレームとインターリーブして再構築
	std::string payload(portus::kServiceFrameMaxLogicalBody, '\0');
	for (std::size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>((i * 13 + 7) & 0xFF);
	const auto chunks = portus::encode_service_message(
		ServiceFrameKind::response, 65534, payload, false, portus::kServiceBudgetIpv6Min);
	CHECK(chunks.has_value());
	CHECK(chunks->size() > 900u);
	for (const auto& wire : *chunks) CHECK(wire.size() <= portus::kServiceBudgetIpv6Min);

	const std::string other_resp = portus::encode_service_frame(ServiceFrameKind::response, 99, "\xa0", true).value();

	ServiceFrameReader reader;
	ServiceFrameReassembler reassembler;
	std::optional<ServiceFrame> got_big;
	bool got_other = false;
	for (std::size_t i = 0; i < chunks->size(); ++i) {
		reader.append((*chunks)[i]);
		if (i == 10) reader.append(other_resp);
		while (auto phys = reader.next()) {
			if (auto logical = reassembler.push(std::move(*phys))) {
				if (logical->request_id == 99) got_other = true;
				else got_big = std::move(*logical);
			}
		}
	}
	CHECK(!reader.failed() && !reassembler.failed());
	CHECK(got_other && got_big.has_value());
	CHECK_EQ(got_big->kind, ServiceFrameKind::response);
	CHECK_EQ(got_big->request_id, 65534u);
	CHECK(!got_big->end_stream);
	CHECK_EQ(got_big->body, payload);
	CHECK_EQ(reassembler.active_count(), 0u);
	CHECK_EQ(reassembler.buffered_bytes(), 0u);
}

TEST(service_frame_reassembly_p0_counterexamples, "service_frame: P0 反例 (push 追い越し・微小チャンク・サイクル・1チャンク完結・期限切れ) を拒否する") {
	//1. 同一 (dirBit=1, firstId=7) でチャンク化 response の途中に非チャンク push が割り込む (P0-2 反例)
	{
		ServiceFrameReassembler reassembler;
		ServiceFrameReader reader;
		reader.append(portus::encode_service_chunk(ServiceFrameKind::response, 7, 7, 8, std::string(600, 'a'), false).value());
		auto c1 = reader.next();
		CHECK(c1.has_value());
		CHECK(!reassembler.push(std::move(*c1)).has_value());
		CHECK(!reassembler.failed());
		reader.append(portus::encode_service_frame(ServiceFrameKind::push, 7, "\xa0", false).value());
		auto overtake = reader.next();
		CHECK(overtake.has_value());
		CHECK(!reassembler.push(std::move(*overtake)).has_value());
		CHECK(reassembler.failed());
	}

	//2. 同一 (dirBit=1, firstId=7) でチャンク化 push の途中に非チャンク push が割り込む (P0-2 反例 B)
	{
		ServiceFrameReassembler reassembler;
		ServiceFrameReader reader;
		reader.append(portus::encode_service_chunk(ServiceFrameKind::push, 7, 7, 8, std::string(600, 'a'), false).value());
		CHECK(!reassembler.push(*reader.next()).has_value());
		reader.append(portus::encode_service_frame(ServiceFrameKind::push, 7, "\xa0", true).value());
		CHECK(!reassembler.push(*reader.next()).has_value());
		CHECK(reassembler.failed());
	}

	//3. 非最終チャンクが min_non_final_fragment (512B) 未満 (P0-3 反例 B)
	{
		ServiceFrameReassembler reassembler;
		ServiceFrameReader reader;
		reader.append(portus::encode_service_chunk(ServiceFrameKind::request, 7, 7, 8, "small", true).value());
		CHECK(!reassembler.push(*reader.next()).has_value());
		CHECK(reassembler.failed());
	}

	//4. 1 チャンク完結 (requestId==firstId && nextId==0) は encode でも decode でも拒否
	CHECK(!portus::encode_service_chunk(ServiceFrameKind::request, 7, 7, 0, std::string(600, 'a'), true).has_value());
	//自己リンク (nextId==requestId) や firstId 戻りも拒否
	CHECK(!portus::encode_service_chunk(ServiceFrameKind::request, 8, 7, 8, std::string(600, 'a'), true).has_value());
	CHECK(!portus::encode_service_chunk(ServiceFrameKind::request, 8, 7, 7, std::string(600, 'a'), true).has_value());

	//5. サイクル (7 -> 8 -> 9 -> 8) を拒否
	{
		ServiceFrameReassembler reassembler;
		ServiceFrameReader reader;
		reader.append(portus::encode_service_chunk(ServiceFrameKind::request, 7, 7, 8, std::string(600, 'a'), true).value());
		reader.append(portus::encode_service_chunk(ServiceFrameKind::request, 8, 7, 9, std::string(600, 'b'), true).value());
		reader.append(portus::encode_service_chunk(ServiceFrameKind::request, 9, 7, 8, std::string(600, 'c'), true).value());
		CHECK(!reassembler.push(*reader.next()).has_value());
		CHECK(!reassembler.push(*reader.next()).has_value());
		CHECK(!reassembler.failed());
		CHECK(!reassembler.push(*reader.next()).has_value());
		CHECK(reassembler.failed());
	}

	//6. 続きのチャンクが届かないままの期限切れ
	{
		ServiceFrameReassembler reassembler;
		const auto t0 = ServiceFrameReassembler::Clock::now();
		CHECK(!reassembler.push(ServiceFrame(chunks_of(ServiceFrameKind::request, 7, 3000)[0]), t0).has_value());
		CHECK(reassembler.check_timeouts(t0 + portus::kServiceFrameReassemblyIdle));
		CHECK(!reassembler.check_timeouts(t0 + portus::kServiceFrameReassemblyIdle + 1ms));
		CHECK(reassembler.failed());
	}
}

TEST(service_frame_slow_line, "service_frame: 全体で 10 秒を超えても、チャンクが届き続ける間は受け取る") {
	ServiceFrameReassembler reassembler;
	auto now = ServiceFrameReassembler::Clock::now();
	const auto started = now;
	const auto slow = chunks_of(ServiceFrameKind::response, 7, portus::kServiceFrameMaxLogicalBody, portus::kServiceBudgetTlsRecord);
	std::optional<ServiceFrame> whole;
	for (const ServiceFrame& chunk : slow) {
		CHECK(!whole.has_value() && reassembler.check_timeouts(now));
		whole = reassembler.push(ServiceFrame(chunk), now);
		CHECK(!reassembler.failed());
		now += 9s;
	}
	CHECK(whole && whole->body.size() == portus::kServiceFrameMaxLogicalBody);
	CHECK(now - started > 500s);
}

TEST(service_frame_idle_is_per_message, "service_frame: 期限は再構築ごとに数え、ほかの番号のチャンクでは延びない") {
	const auto t0 = ServiceFrameReassembler::Clock::now();
	const auto stalled = chunks_of(ServiceFrameKind::response, 7, 3000);
	const auto moving = chunks_of(ServiceFrameKind::response, 8, 20000);
	for (const bool by_push : { true, false }) {
		ServiceFrameReassembler reassembler;
		(void)reassembler.push(ServiceFrame(stalled[0]), t0);
		(void)reassembler.push(ServiceFrame(moving[0]), t0);
		(void)reassembler.push(ServiceFrame(moving[1]), t0 + 9s);
		CHECK(reassembler.check_timeouts(t0 + 10s));
		if (by_push) (void)reassembler.push(ServiceFrame(stalled[1]), t0 + 11s);
		else CHECK(!reassembler.check_timeouts(t0 + 11s));
		CHECK(reassembler.failed());
	}
}

TEST(service_frame_eight_at_once, "service_frame: 最大の body を 8 件混ぜて受け取り、分割しないフレームは数えず、9 件目の分割で切る") {
	ServiceFrameReassembler reassembler;
	std::vector<std::vector<ServiceFrame>> sending;
	for (std::uint16_t id = 1; id <= portus::kServiceFrameMaxReassemblies; ++id) {
		//向きの違う番号空間 (request と response) も合わせて数える
		sending.push_back(chunks_of(id % 2 == 0 ? ServiceFrameKind::request : ServiceFrameKind::response, id, portus::kServiceFrameMaxLogicalBody, portus::kServiceBudgetTlsRecord));
	}
	std::size_t done = 0;
	for (std::size_t at = 0; at < sending[0].size(); ++at) {
		for (const auto& message : sending) done += reassembler.push(ServiceFrame(message[at])).has_value() ? 1 : 0;
		if (at == 0) {
			CHECK_EQ(reassembler.active_count(), portus::kServiceFrameMaxReassemblies);
			CHECK(reassembler.push(ServiceFrame{ .kind = ServiceFrameKind::push, .request_id = 99, .body = "\xa0" }).has_value());
		}
	}
	CHECK(!reassembler.failed());
	CHECK_EQ(done, portus::kServiceFrameMaxReassemblies);
	CHECK_EQ(reassembler.buffered_bytes(), 0u);

	for (const auto& message : sending) CHECK(!reassembler.push(ServiceFrame(message[0])).has_value() && !reassembler.failed());
	CHECK(!reassembler.push(ServiceFrame(chunks_of(ServiceFrameKind::response, 100, 3000)[0])).has_value());
	CHECK(reassembler.failed());
}

TEST(service_frame_budget_floor, "service_frame: 最小の fragment を割る frameBudget を送る前に断り、下限では最大の body が枚数の上限に収まる") {
	for (const std::size_t budget : { std::size_t{ 64 }, portus::kServiceBudgetMin - 1, portus::kServiceFrameMaxWireBytes + 1 }) {
		CHECK(!portus::encode_service_message(ServiceFrameKind::response, 7, std::string(3000, 'a'), true, budget).has_value());
		CHECK(!portus::encode_service_message(ServiceFrameKind::response, 7, "\xa0", true, budget).has_value());
	}
	CHECK(!portus::encode_service_message(ServiceFrameKind::response, 7, std::string(portus::kServiceFrameMaxLogicalBody + 1, 'a'), true).has_value());
	const auto smallest = chunks_of(ServiceFrameKind::response, 7, portus::kServiceFrameMaxLogicalBody, portus::kServiceBudgetMin);
	CHECK_EQ(smallest.size(), portus::kServiceFrameMaxChunks);
	ServiceFrameReassembler reassembler;
	std::optional<ServiceFrame> whole;
	for (const ServiceFrame& chunk : smallest) whole = reassembler.push(ServiceFrame(chunk));
	CHECK(whole && !reassembler.failed() && whole->body.size() == portus::kServiceFrameMaxLogicalBody);
}

TEST(service_frame_assembling, "service_frame: 再構築が途中の番号を、向きごとに答える") {
	ServiceFrameReassembler reassembler;
	const auto message = chunks_of(ServiceFrameKind::push, 7, 1500);
	CHECK_EQ(message.size(), 2u);
	(void)reassembler.push(ServiceFrame(message[0]));
	CHECK(reassembler.assembling(ServiceFrameKind::push, 7) && reassembler.assembling(ServiceFrameKind::response, 7));
	CHECK(!reassembler.assembling(ServiceFrameKind::request, 7) && !reassembler.assembling(ServiceFrameKind::push, 8));
	CHECK(reassembler.push(ServiceFrame(message[1])).has_value());
	CHECK(!reassembler.assembling(ServiceFrameKind::push, 7));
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
