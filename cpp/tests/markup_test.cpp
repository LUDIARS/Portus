// Domain: foundation-runtime
#include "portus/http.hpp"
#include "portus/markup.hpp"
#include "test.hpp"

#include <array>
#include <string>
#include <string_view>

using namespace portus::markup;

namespace {

//誤ったひな形は html() に渡すとコンパイルが通らないので、読み手だけを直接呼ぶ
template <std::size_t Count>
consteval bool refuses(std::string_view source) {
	std::array<detail::Place, Count> places{};
	return detail::Reader<Count>(source, places).read() != nullptr;
}

static_assert(!refuses<0>("<!doctype html><p class=\"a\">x<br></p>"));
static_assert(!refuses<2>("<a href=\"/t/{}\">{}</a>"));
static_assert(!refuses<1>("<input type=\"text\" {}>"));
static_assert(!refuses<0>("<script src=\"/a.js\" defer></script>"));

static_assert(refuses<0>("<p>x"), "閉じていないタグ");
static_assert(refuses<0>("<p><b>x</p></b>"), "交差したタグ");
static_assert(refuses<0>("</p>"), "開いていないタグ");
static_assert(refuses<0>("<P>x</P>"), "大文字のタグ");
static_assert(refuses<0>("<p class=a>x</p>"), "引用符の無い属性");
static_assert(refuses<0>("<p class='a'>x</p>"), "一重引用符の属性");
static_assert(refuses<0>("<p class=\"a\"id=\"b\">x</p>"), "続いた属性");
static_assert(refuses<0>("<p class=\"a>x</p>"), "終わらない属性の値");
static_assert(refuses<0>("<button onclick=\"go()\">x</button>"), "イベントの属性");
static_assert(refuses<0>("<!-- x -->"), "コメント");
static_assert(refuses<0>("a > b") && refuses<0>("a {b}"), "余った記号");
static_assert(refuses<1>("<script>{}</script>") && refuses<1>("<style>{}</style>"), "script と style の中の値");
static_assert(refuses<1>("<p style=\"color:{}\">x</p>"), "style 属性の中の値");
static_assert(refuses<1>("<iframe srcdoc=\"{}\"></iframe>"), "srcdoc の中の値");
static_assert(refuses<1>("<a href=\"javascript:{}\">x</a>"), "ほかの scheme に続く値");
static_assert(refuses<1>("<a href=\"//{}\">x</a>"), "ホスト名になる値");
static_assert(refuses<1>("<a href=\"{}/x\">x</a>"), "全体のアドレスに続く文字");
static_assert(refuses<1>("<{}>x</p>") && refuses<1>("<p {}=\"x\">x</p>"), "タグと属性の名前になる値");
static_assert(refuses<1>("<p>{}{}</p>") && refuses<2>("<p>{}</p>"), "値の数の違い");

static_assert(!detail::fits<std::string>(detail::Slot::link), "文字列はアドレスの全体になれない");
static_assert(!detail::fits<Html>(detail::Slot::attribute), "HTML は属性に入らない");
static_assert(!detail::fits<bool>(detail::Slot::text), "真偽値は本文に入らない");
static_assert(!detail::fits<const char*>(detail::Slot::flag), "文字列は属性の名前になれない");

}

TEST(markup_escapes, "markup: 本文と属性の値をエスケープする") {
	const std::string hostile = "\"'><script>&amp;";
	CHECK_EQ(html("<p title=\"{}\">{}</p>", hostile, hostile).str(),
		"<p title=\"&quot;&#39;&gt;&lt;script&gt;&amp;amp;\">&quot;&#39;&gt;&lt;script&gt;&amp;amp;</p>");
	CHECK_EQ(html("<p>{} {} {}</p>", 3, "字", std::string_view("b")).str(), "<p>3 字 b</p>");
	CHECK_EQ(html("<textarea>{}</textarea>", "</textarea>").str(), "<textarea>&lt;/textarea&gt;</textarea>");
}

TEST(markup_addresses, "markup: アドレスの一部は符号化し、全体は同じサイトか http(s) だけを通す") {
	CHECK_EQ(html("<a href=\"/items/{}/x?q={}\">{}</a>", "a/b?c", "d&e f", 3).str(), "<a href=\"/items/a%2Fb%3Fc/x?q=d%26e%20f\">3</a>");
	//encodeURIComponent が残す一重引用符も、属性の中で閉じる
	CHECK_EQ(html("<a href=\"/items/{}\">x</a>", "it's").str(), "<a href=\"/items/it&#39;s\">x</a>");
	for (const char* bad : { "javascript:alert(1)", " javascript:x", "JAVASCRIPT:x", "java\tscript:x", "data:text/html,x", "//other.test/", "/\\other.test",
			"items", "", "/a\nb", "https://a b" }) {
		CHECK_EQ(html("<a href=\"{}\">x</a>", Link(bad)).str(), "<a href=\"#\">x</a>");
	}
	CHECK_EQ(html("<a href=\"{}\">x</a>", Link("HTTPS://example.test/?a=1&b=\"")).str(), "<a href=\"HTTPS://example.test/?a=1&amp;b=&quot;\">x</a>");
	CHECK_EQ(html("<form action=\"{}\"></form>", Link("/items?a=1")).str(), "<form action=\"/items?a=1\"></form>");
}

TEST(markup_composes, "markup: 値の無い属性と、部品のつなぎ合わせ") {
	CHECK_EQ(html("<option {}>a</option>", selected(true)).str(), "<option selected>a</option>");
	CHECK_EQ(html("<option {}>a</option>", selected(false)).str(), "<option >a</option>");
	Html rows;
	CHECK(rows.empty());
	for (const char* name : { "<a>", "b" }) rows += html("<li>{}</li>", name);
	CHECK_EQ(html("<ul>{}</ul>", rows).str(), "<ul><li>&lt;a&gt;</li><li>b</li></ul>");
	//応答にするときは portus::html に文字列を渡す
	CHECK_EQ(portus::html(rows.str()).body, rows.str());
}
