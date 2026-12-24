// Domain: web-source
//期待する文は、zod 4.5.4 が実際に出したもの
#include "portus/web/text/shape_check.hpp"

#include "portus/web/text/pretty_json.hpp"
#include "check_text.hpp"

using namespace portus::web;
using portus::Json;

TEST(shape_paths, "形の確かめ: どこが違うかを、外側からの道で示す") {
	const Json written = Json::object({ { "list", Json::array({ Json::object({ { "name", 5 } }) }) } });
	js::ShapeChecker check;
	const js::Spot root(written);
	const js::Spot list = root.key("list");
	const js::Spot item = list.item(0);
	CHECK(check.object(item));
	(void)check.text(item.key("name"));
	CHECK(!check.passed());
	CHECK_STR(check.message(), "[\n  {\n    \"expected\": \"string\",\n    \"code\": \"invalid_type\",\n    \"path\": [\n      \"list\",\n      0,\n      \"name\"\n    ],\n"
		"    \"message\": \"Invalid input: expected string, received number\"\n  }\n]");
}

TEST(shape_dates, "形の確かめ: 日付は暦にあるものだけ、時刻は Z で終わるものだけ") {
	const auto passes = [](const char* text, auto check_with) {
		js::ShapeChecker check;
		const Json value(text);
		(void)(check.*check_with)(js::Spot(value));
		return check.passed();
	};
	for (const char* date : { "2024-02-29", "2000-02-29", "0000-02-29", "9999-12-31" }) CHECK(passes(date, &js::ShapeChecker::date));
	for (const char* date : { "2023-02-29", "1900-02-29", "2026-04-31", "2026-1-2", "2026-01-02 ", "" }) CHECK(!passes(date, &js::ShapeChecker::date));
	for (const char* time : { "2026-01-02T23:59:59Z", "2026-01-02T00:00:00.123456789Z" }) CHECK(passes(time, &js::ShapeChecker::utc_time));
	for (const char* time : { "2026-01-02T23:59:60Z", "2026-01-02T23:59Z", "2026-01-02T23:59:59", "2026-01-02T23:59:59.Z", "2026-01-02T23:59:59.1+00:00", "2026-01-02t23:59:59Z" }) {
		CHECK(!passes(time, &js::ShapeChecker::utc_time));
	}
}

TEST(shape_url, "形の確かめ: URL は前後の空白と、中の改行を落として返す") {
	js::ShapeChecker check;
	const Json value("  https://a.test/x\n?y \t");
	CHECK_STR(check.web_url(js::Spot(value), "x").as_string(), "https://a.test/x?y");
	CHECK(check.passed());
}
