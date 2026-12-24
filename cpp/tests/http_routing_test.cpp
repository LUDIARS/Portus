// Domain: http-server
//ルータの照合 (strict・HEAD・末尾ワイルドカード)、クエリの先勝ち取得、同名ヘッダの連結
#include "portus/http.hpp"
#include "test.hpp"

using namespace portus;

namespace {

Reply ok_handler(RequestContext&) {
	return "ok";
}

RouteDef named(const char* method, const char* path, const char* name) {
	return RouteDef(method, path, ok_handler, Json::object({ { "n", name } }));
}

std::string name_of(const Router& router, std::string_view method, std::string_view url) {
	const auto m = router.match(method, url);
	return m ? m->def->meta.at("n").as_string() : "-";
}

}

TEST(router_strict_paths, "ルータ: strict_paths は末尾スラッシュと空の区切りを区別する") {
	RouterOptions strict;
	strict.strict_paths = true;
	const Router router({
		named("GET", "/", "root"),
		named("GET", "/api/health", "health"),
		named("GET", "/meetings/", "meetings-slash"),
		named("GET", "/meeting/{id}", "meeting"),
	}, strict);

	CHECK_EQ(name_of(router, "GET", "/"), "root");
	CHECK_EQ(name_of(router, "GET", "/api/health"), "health");
	CHECK_EQ(name_of(router, "GET", "/api/health?x=1"), "health");
	CHECK_EQ(name_of(router, "GET", "/api/health/"), "-");
	CHECK_EQ(name_of(router, "GET", "//api/health"), "-");
	CHECK_EQ(name_of(router, "GET", "/api//health"), "-");
	CHECK_EQ(name_of(router, "GET", "/meetings/"), "meetings-slash");
	CHECK_EQ(name_of(router, "GET", "/meetings"), "-");
	CHECK_EQ(name_of(router, "GET", "/meeting/abc"), "meeting");
	CHECK_EQ(name_of(router, "GET", "/meeting/"), "-");	//変数は空の区切りに一致しない
	CHECK_EQ(name_of(router, "GET", "/meeting/abc/"), "-");
	CHECK_EQ(name_of(router, "GET", "//"), "-");
	CHECK(router.options().strict_paths);

	//strict では表のパスを / で始める
	CHECK_THROWS(Router({ { "GET", "api/health", ok_handler } }, strict));
}

TEST(router_default_paths, "ルータ: 既定は従来どおり空の区切りを捨て、HEAD を GET で受けない") {
	const Router router({ { "GET", "/api/health", ok_handler } });
	CHECK(!router.options().strict_paths);
	CHECK(!router.options().head_uses_get);
	CHECK(router.match("GET", "/api/health/").has_value());
	CHECK(router.match("GET", "//api//health").has_value());
	CHECK(!router.match("HEAD", "/api/health").has_value());
	CHECK(!router.match("OPTIONS", "/api/health").has_value());
}

TEST(router_head_uses_get, "ルータ: head_uses_get で HEAD を GET の行でも受け、表の上から最初の一致を使う") {
	RouterOptions options;
	options.head_uses_get = true;
	const Router router({
		named("GET", "/a", "a-get"),
		named("HEAD", "/a", "a-head"),
		named("HEAD", "/b", "b-head"),
		named("GET", "/b", "b-get"),
		named("POST", "/c", "c-post"),
	}, options);

	CHECK_EQ(name_of(router, "HEAD", "/a"), "a-get");
	CHECK_EQ(name_of(router, "HEAD", "/b"), "b-head");
	CHECK_EQ(name_of(router, "GET", "/a"), "a-get");
	CHECK_EQ(name_of(router, "HEAD", "/c"), "-");	//GET 以外の行は HEAD を受けない
	CHECK_EQ(name_of(router, "POST", "/a"), "-");
}

TEST(router_tail_wildcard, "ルータ: {name:*} は 0 個以上の残りの区切りを受け取ったまま受け、最後の区切りにだけ書ける") {
	const Router router({
		{ "GET", "/files/{rest:*}", ok_handler },
		{ "GET", "/user/{id:number}/{tail:*}", ok_handler },
	});

	const auto files = router.match("GET", "/files/a/b%20c/d.txt?x=1");
	CHECK(files.has_value());
	CHECK_EQ(files->params.at("rest").as_string(), "a/b%20c/d.txt");	//残りは復号しない
	CHECK_EQ(files->query.at("rest").as_string(), "a/b%20c/d.txt");
	CHECK_EQ(files->query.at("x").as_string(), "1");
	CHECK_EQ(router.match("GET", "/files")->params.at("rest").as_string(), "");	//残りが無くても (接頭辞そのものにも) 一致する
	CHECK(!router.match("GET", "/filesx/a").has_value());
	CHECK(!router.match("POST", "/files/a").has_value());
	//復号すると / になる区切りや不正な % 列も、残りの中なら受け取ったまま一致する (Hono の末尾 * と同じ)
	CHECK_EQ(router.match("GET", "/files/a%2Fb")->params.at("rest").as_string(), "a%2Fb");
	CHECK_EQ(router.match("GET", "/files/%E0%A4%A/x")->params.at("rest").as_string(), "%E0%A4%A/x");
	//固定の区切りは従来どおり復号してから比べ、復号できなければ一致させない
	CHECK(router.match("GET", "/fil%65s/a").has_value());
	CHECK(!router.match("GET", "/fil%E0%A4%A/a").has_value());

	const auto user = router.match("GET", "/user/7/x/y");
	CHECK(user.has_value());
	CHECK_EQ(user->params.at("id").as_number(), 7);
	CHECK_EQ(user->params.at("tail").as_string(), "x/y");
	CHECK(!router.match("GET", "/user/abc/x").has_value());
	CHECK(!router.match("GET", "/user/%E0%A4%A/x").has_value());	//変数の区切りは復号できなければ一致させない

	//GLab のような名前空間: 配下の要求はどれも表の行に一致し、not_found へ落ちない
	const Router glab({ { "GET", "/api/integrations/glab/{rest:*}", ok_handler } });
	CHECK_EQ(glab.match("GET", "/api/integrations/glab/meetings/a%2Fb")->params.at("rest").as_string(), "meetings/a%2Fb");
	CHECK(glab.match("GET", "/api/integrations/glab/%ZZ").has_value());
	CHECK(glab.match("GET", "/api/integrations/glab").has_value());

	//途中に置くと、どこまでを受けるかが表から読めない
	CHECK_THROWS(Router({ { "GET", "/files/{rest:*}/meta", ok_handler } }));
	//型の分からない {..} は従来どおりリテラル
	const Router literal({ { "GET", "/{x:unknown}", ok_handler } });
	CHECK(literal.match("GET", "/{x:unknown}").has_value());
	CHECK(!literal.match("GET", "/value").has_value());

	RouterOptions strict;
	strict.strict_paths = true;
	const Router s({ { "GET", "/files/{rest:*}", ok_handler } }, strict);
	CHECK_EQ(s.match("GET", "/files/a//b/")->params.at("rest").as_string(), "a//b/");
	CHECK_EQ(s.match("GET", "/files")->params.at("rest").as_string(), "");
	CHECK_EQ(s.match("GET", "/files/")->params.at("rest").as_string(), "");
	CHECK(!s.match("GET", "//files/a").has_value());
}

TEST(router_has_path, "ルータ: has_path はメソッドを問わずパスだけを照合する") {
	const Router router({ { "POST", "/api/items/{id:number}", ok_handler } });
	CHECK(router.has_path("/api/items/3?x=1"));
	CHECK(!router.has_path("/api/items/x"));
	CHECK(!router.has_path("/api/other"));
	CHECK(!router.has_path("/api/items/%E0%A4%A"));
	CHECK(!router.match("OPTIONS", "/api/items/3").has_value());
}

TEST(route_def_helpers, "ルート定義: 本文上限と merge_body の抑止を表の 1 行に書ける") {
	const RouteDef limited = RouteDef("POST", "/upload", ok_handler).with_body_limit(64).without_body_merge();
	CHECK(limited.max_body_bytes.has_value());
	CHECK_EQ(*limited.max_body_bytes, 64u);
	CHECK(!limited.should_merge_body);
	CHECK(!limited.body_too_large);

	const RouteDef with_reply = RouteDef("POST", "/x", ok_handler).with_body_limit(1, [](const RequestHead&) { return text("big", 413); });
	CHECK(static_cast<bool>(with_reply.body_too_large));

	const RouteDef plain("GET", "/", ok_handler);
	CHECK(!plain.max_body_bytes.has_value());
	CHECK(plain.should_merge_body);

	//表の一覧にもそのまま残る
	const Router router({ limited, plain });
	CHECK_EQ(*router.list()[0].max_body_bytes, 64u);
}

TEST(query_first_value, "クエリ: first_query_value は最初の値を返す (ctx.query は後勝ち)") {
	const std::string target = "/meetings?meeting=a&meeting=b&sp=x+y%20z&flag&bad=%zz&%6Beyed=1&&empty=";
	CHECK_EQ(*first_query_value(target, "meeting"), "a");
	CHECK_EQ(parse_query_string(target.substr(target.find('?') + 1)).at("meeting").as_string(), "b");
	CHECK_EQ(*first_query_value(target, "sp"), "x y z");
	CHECK_EQ(*first_query_value(target, "flag"), "");
	CHECK_EQ(*first_query_value(target, "bad"), "%zz");	//不正な % 列はそのまま
	CHECK_EQ(*first_query_value(target, "keyed"), "1");	//キーも復号してから比べる
	CHECK_EQ(*first_query_value(target, "empty"), "");
	CHECK(!first_query_value(target, "missing").has_value());
	CHECK(!first_query_value("/no-query", "a").has_value());
	CHECK(!first_query_value("/p?", "a").has_value());

	RequestContext ctx;
	ctx.target = target;
	CHECK_EQ(*ctx.query_first("meeting"), "a");
	CHECK(!ctx.client_disconnected());	//接続に結び付いていない文脈は切断扱いにしない
}

TEST(headers_combined, "ヘッダ: combined は同名ヘッダを届いた順に \", \" で連結する") {
	Headers h;
	h.add("X-A", "1");
	h.add("Accept", "text/html");
	h.add("x-a", "2, 3");
	h.add("X-Empty", "");
	CHECK_EQ(*h.combined("x-a"), "1, 2, 3");
	CHECK_EQ(*h.combined("accept"), "text/html");
	CHECK_EQ(*h.combined("x-empty"), "");
	CHECK(!h.combined("missing").has_value());
	CHECK_EQ(h.get("x-a"), "1");	//get は従来どおり最初の 1 つ
}
