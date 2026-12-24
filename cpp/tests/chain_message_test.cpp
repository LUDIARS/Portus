// Domain: service-chain
#include "portus/chain_message.hpp"

#include <string>

#include "portus/cbor.hpp"
#include "test.hpp"

using portus::ChainState;
using portus::Json;
using portus::UnitStatus;

static std::string envelope_with(const std::string& row, const std::string& state = "pending", const std::string& rest = "") {
	return R"({"chain":"c-81","call":"1.2","seq":9,"chainState":")" + state + "\"" + rest + R"(,"trace":[)" + row + "]}";
}

static bool accepts(const std::string& text) {
	const auto parsed = portus::parse_chain_envelope(Json::parse(text));
	CHECK_EQ(parsed.value.has_value(), parsed.problem.empty());
	return parsed.value.has_value();
}

TEST(chain_unit_ids, "chain: 単位の識別は 8 段・999 番までで、番号順に並ぶ") {
	for (const char* good : { "1", "1.1", "1.999", "1.2.3.4.5.6.7.8" }) CHECK(portus::chain_unit_valid(good));
	for (const char* bad : { "", "2", "1.", "1.0", "1.01", "1.1000", ".1", "1..1", "11", "1.a", "1.2.3.4.5.6.7.8.9", "1 " }) CHECK(!portus::chain_unit_valid(bad));
	CHECK_EQ(portus::chain_unit_depth("1.4.2"), 3u);
	CHECK_EQ(portus::chain_unit_parent("1.4.2"), "1.4");
	CHECK_EQ(portus::chain_unit_parent("1"), "");
	CHECK_EQ(portus::chain_unit_number("1.4.12"), 12u);
	CHECK(portus::chain_unit_is_under("1.4.2", "1.4"));
	CHECK(!portus::chain_unit_is_under("1.42", "1.4"));
	CHECK(!portus::chain_unit_is_under("1.4", "1.4"));
	CHECK(portus::chain_unit_before("1.2", "1.10"));
	CHECK(portus::chain_unit_before("1.2", "1.2.1"));
	CHECK(!portus::chain_unit_before("1.2.1", "1.2"));
	CHECK(!portus::chain_unit_before("1.2", "1.2"));
	CHECK_EQ(portus::chain_unit_child("1.4", 2).value(), "1.4.2");
	CHECK(!portus::chain_unit_child("1.2.3.4.5.6.7.8", 1).has_value());
	CHECK(!portus::chain_unit_child("1", 1000).has_value());
}

TEST(chain_envelope_round_trip, "chain: 封筒を JSON と CBOR で往復する") {
	const std::string text = R"({"chain":"c-81","call":"1","seq":24,"chainState":"succeeded","data":{"scenes":5},"trace":[)"
		R"({"unit":"1.4","name":"scene-graph","after":"1.3","status":"succeeded","seq":23,"startedAt":"2026-12-25T01:02:03.004Z","result":{"scenes":["s1"]}},)"
		R"({"unit":"1","name":"scene-structure","status":"succeeded","seq":24}]})";
	const auto parsed = portus::parse_chain_envelope(Json::parse(text));
	CHECK(parsed.value.has_value());
	CHECK_EQ(parsed.value->state, ChainState::succeeded);
	CHECK_EQ(parsed.value->trace.size(), 2u);
	CHECK_EQ(portus::to_json(*parsed.value).dump(), text);
	const auto wire = portus::cbor_encode(portus::to_json(*parsed.value));
	const auto decoded = portus::cbor_decode(*wire.bytes);
	CHECK(portus::parse_chain_envelope(*decoded.value).value == parsed.value);
}

TEST(chain_envelope_rejects, "chain: 封筒の矛盾を拒否する") {
	CHECK(accepts(envelope_with("")));
	CHECK(accepts(envelope_with(R"({"unit":"1.2","name":"a","status":"running","seq":1})")));
	const std::string bad[] = {
		R"({"chain":"c","call":"1","seq":1,"chainState":"pending"})",
		R"([])",
		envelope_with("", "pending", R"(,"extra":1)"),
		envelope_with("", "succeeded"),														//data が無い
		envelope_with("", "done"),
		envelope_with(R"({"unit":"1.2","name":"a","status":"succeeded","seq":1})"),			//根と chainState が違う
		envelope_with(R"({"unit":"1.2","name":"a","status":"skipped","seq":1})"),
		envelope_with(R"({"unit":"1.2","name":"a","status":"running","seq":1,"result":{}})"),	//根の行に result
		envelope_with(R"({"unit":"1.3","name":"a","status":"running","seq":1})"),				//call の外
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":10})"),			//封筒の seq を超える
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":2},{"unit":"1.2.2","name":"a","status":"running","seq":2})"),
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":2},{"unit":"1.2.1","name":"a","status":"running","seq":3})"),
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"failed","seq":1,"effect":"none"})"),	//error が無い
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"cancelled","seq":1})"),				//effect が無い
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"succeeded","seq":1,"error":{"kind":"x","retryable":false}})"),
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":1})", "cancelled"),		//終わったチェーンに動いている単位
		envelope_with(R"({"unit":"1.2.1","name":"a","after":"1.2.2","status":"accepted","seq":1})"),
		envelope_with(R"({"unit":"1.2.2","name":"a","after":"1.1","status":"accepted","seq":1})"),
		envelope_with(R"({"unit":"1.2.1","name":"A","status":"running","seq":1})"),
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":1.5})"),
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":1,"startedAt":"2026-12-25"})"),
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":1,"result":null})"),
		envelope_with(R"({"unit":"1.2.1","name":"a","status":"running","seq":1,"req":{"to":"x","operation":"Y"}})"),
	};
	for (const std::string& text : bad) CHECK(!accepts(text));
}

TEST(chain_requests, "chain: ctx・ReadChain・CancelChain を読み書きし、範囲の外を拒否する") {
	const std::string context = R"({"chain":"c-81","call":"1.4","unitLimit":200,"waitMs":500,"deadline":"2026-12-25T00:00:00.000Z"})";
	const auto parsed = portus::parse_chain_context(Json::parse(context));
	CHECK(parsed.value && parsed.value->deadline_ms && *parsed.value->deadline_ms == 1798156800000);
	CHECK_EQ(portus::to_json(*parsed.value).dump(), context);
	for (const char* bad : {
			 R"({"chain":"c","call":"1"})",
			 R"({"chain":"c","call":"1","unitLimit":0})",
			 R"({"chain":"c","call":"1","unitLimit":257})",
			 R"({"chain":"-c","call":"1","unitLimit":1})",
			 R"({"chain":"c","call":"1","unitLimit":1,"waitMs":0})",
			 R"({"chain":"c","call":"1","unitLimit":1,"deadline":"2026-12-25T00:00:00Z"})",
		 }) CHECK(!portus::parse_chain_context(Json::parse(bad)).value.has_value());

	const std::string read = R"({"chain":"c-81","call":"1","afterSeq":0})";
	CHECK_EQ(portus::to_json(*portus::parse_read_chain(Json::parse(read)).value).dump(), read);
	CHECK(!portus::parse_read_chain(Json::parse(R"({"chain":"c","call":"1","afterSeq":-1})")).value.has_value());
	const std::string cancel = R"({"chain":"c-81","call":"1","cancelId":"x1","reason":"user-request"})";
	CHECK_EQ(portus::to_json(*portus::parse_cancel_chain(Json::parse(cancel)).value).dump(), cancel);
	const std::string reply = R"({"disposition":"already-requested","chainState":"pending","seq":7})";
	CHECK_EQ(portus::to_json(*portus::parse_cancel_chain_reply(Json::parse(reply)).value).dump(), reply);
}

TEST(chain_problem_has_no_input, "chain: 読めない理由に、相手が送った値を写さない") {
	const auto parsed = portus::parse_chain_context(Json::parse(R"({"secret-key":"secret-value"})"));
	CHECK(!parsed.value.has_value());
	CHECK(parsed.problem.find("secret") == std::string::npos);
}
