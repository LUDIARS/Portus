// Domain: web-source
#include "portus/web/xml/loose_parser.hpp"

#include <cstddef>
#include <exception>
#include <string>
#include <string_view>

#include "check_text.hpp"

using namespace portus::web;

namespace {

std::string error_of(std::string_view xml) {
	try {
		(void)xml::parse_loose(xml);
		return "";
	} catch (const std::exception& error) {
		return error.what();
	}
}

std::string repeated(std::string_view text, std::size_t count) {
	std::string out;
	for (std::size_t i = 0; i < count; ++i) out += text;
	return out;
}

}

//期待値は Node 版の fast-xml-parser の結果
TEST(xml_loose, "XML: 名前空間・CDATA・属性・閉じ忘れ") {
	const xml::Node root = xml::parse_loose("<a:r x:k=' 1 ' xmlns:x='2' bare><b> 一 <!-- x -->二 <c/> 三 </b><d>外<![CDATA[ <内> ]]></d><e>&amp;&own;</e><f>開いたまま<g>x</g>");
	const xml::Node* r = root.only("r");
	CHECK(r != nullptr && r->attribute("k") && *r->attribute("k") == "1" && !r->attribute("bare") && !r->attribute("x"));
	if (!r) return;
	CHECK_STR(r->only("b")->text(), "一 二三");
	CHECK_STR(r->only("d")->text(), " <内> ");
	CHECK_STR(r->only("e")->text(), "&amp;&own;");
	CHECK(!r->only("e")->has_parts());
	CHECK_STR(r->only("f")->text(), "開いたまま");
	CHECK(r->only("nothing") == nullptr && r->all("nothing").empty());
}

TEST(xml_refused, "XML: 読めない形と、深すぎる入れ子") {
	CHECK_STR(error_of(repeated("<a>", 101)), "");
	CHECK_STR(error_of(repeated("<a>", 102)), "Maximum nested tags exceeded");
	CHECK_STR(error_of("<!DOCTYPE x [<!ENTITY e SYSTEM \"file:///x\">]><a/>"), "External entities are not supported");
	CHECK_STR(error_of("<!DOCTYPE x ["), "Unclosed DOCTYPE");
	CHECK_STR(error_of("</a><b>"), "Cannot read properties of undefined (reading 'addChild')");
	CHECK_STR(error_of("<a b='>"), "Cannot read properties of undefined (reading 'tagName')");
}

//閉じない札を、見つけるたびに終わりまで探し直すと終わらなくなる
TEST(xml_hostile, "XML: 閉じない札の並んだ大きな入力でも、すぐに終わる") {
	constexpr std::size_t kCount = 100'000;
	for (const char* part : { "<img ", "a=\"b' ", "&#x3042", "<!-- ", "src=\"" }) {
		const std::string text = repeated(part, kCount);
		const xml::Node root = xml::parse_loose("<a><b><![CDATA[" + text + "]]></b><c/></a>");
		CHECK_EQ(root.only("a")->only("b")->text().size(), text.size());
	}
}
