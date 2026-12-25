// Domain: http-server
//HttpServerOptions の選択式の動作: strict・HEAD・生のターゲット・ルートごとの本文上限・受付判定・応答の差し替え・CORS・切断の印・待ち受けアドレス
#include "portus/http.hpp"
#include "portus/net.hpp"
#include "test.hpp"

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

using namespace portus;

namespace {

struct Server {
	LoopThread lt;
	std::shared_ptr<testing::MemorySink> sink = std::make_shared<testing::MemorySink>();
	std::unique_ptr<HttpServer> http;
	int port = 0;

	explicit Server(HttpServerOptions options, const std::string& host = "127.0.0.1") {
		options.log = Logger("test", LogLevel::Debug, { sink });
		http = std::make_unique<HttpServer>(lt.loop(), std::move(options));
		port = http->listen(0, host);
	}
	~Server() { http->close(); }

	FetchResponse request(const std::string& method, const std::string& path, std::string body = "", HeaderList headers = {}) const {
		FetchRequest req;
		req.method = method;
		req.body = std::move(body);
		req.headers = std::move(headers);
		req.timeout_ms = 5000;
		return fetch("http://127.0.0.1:" + std::to_string(port) + path, req);
	}

	std::string raw(const std::string& data, int timeout_ms = 3000) const { return testing::raw_exchange(port, data, timeout_ms); }

	bool logged(const std::string& msg) {
		for (const LogRecord& r : sink->records()) {
			if (r.msg == msg) return true;
		}
		return false;
	}
};

std::string status_of(const std::string& raw) {
	return raw.substr(0, 12);
}

std::string head_of(const std::string& raw) {
	return raw.substr(0, raw.find("\r\n\r\n"));
}

std::string body_of(const std::string& raw) {
	const std::size_t end = raw.find("\r\n\r\n");
	return end == std::string::npos ? "" : raw.substr(end + 4);
}

//応答の最初のヘッダ部から名前 (小文字) の値を取る。無ければ nullopt
std::optional<std::string> header_of(const std::string& raw, const std::string& lower_name) {
	const std::string head = head_of(raw);
	const std::string key = "\r\n" + lower_name + ": ";
	const std::size_t pos = head.find(key);
	if (pos == std::string::npos) return std::nullopt;
	const std::size_t start = pos + key.size();
	return head.substr(start, head.find("\r\n", start) - start);
}

void send_all(socket_t fd, const std::string& data) {
	std::size_t sent = 0;
	while (sent < data.size()) {
		const long n = socket_send(fd, data.data() + sent, data.size() - sent);
		if (n > 0) sent += static_cast<std::size_t>(n);
		else if (!last_error_would_block()) return;
		else wait_socket(fd, kWrite, 100);
	}
}

//host へつないで 1 往復する。つなげない環境では nullopt
std::optional<std::string> raw_exchange_at(const std::string& host, int port, const std::string& data) {
	socket_t fd = kInvalidSocket;
	try {
		fd = connect_tcp(host, port, 1000);
	} catch (const std::runtime_error&) {
		return std::nullopt;
	}
	send_all(fd, data);
	std::string raw;
	char buf[4096];
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	while (std::chrono::steady_clock::now() < deadline) {
		const long n = socket_recv(fd, buf, sizeof(buf));
		if (n > 0) raw.append(buf, static_cast<std::size_t>(n));
		else if (n == 0 || !last_error_would_block()) break;
		else wait_socket(fd, kRead, 50);
	}
	close_socket(fd);
	return raw;
}

std::string request_line(const std::string& method, const std::string& target, const std::string& headers = "", const std::string& body = "") {
	std::string out = method + " " + target + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n" + headers;
	if (!body.empty()) out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
	return out + "\r\n" + body;
}

}

TEST(server_strict_and_head, "サーバ: strict_paths で末尾スラッシュを区別し、head_uses_get で GET の行が本文なしの HEAD に答える") {
	std::atomic<int> head_calls{0};
	HttpServerOptions options;
	options.routing.strict_paths = true;
	options.routing.head_uses_get = true;
	options.routes = {
		{ "GET", "/api/health", [&](RequestContext& ctx) -> Reply {
			if (ctx.method == "HEAD") ++head_calls;	//ハンドラには実際のメソッドが見える
			return json(Json::object({ { "ok", true } }));
		} },
	};
	Server s(std::move(options));

	const std::string head = s.raw(request_line("HEAD", "/api/health"));
	CHECK_EQ(status_of(head), "HTTP/1.1 200");
	CHECK(header_of(head, "content-length") == std::optional<std::string>("11"));	//GET と同じ長さを知らせ、本文は送らない
	CHECK_EQ(body_of(head), "");
	CHECK_EQ(head_calls.load(), 1);

	CHECK_EQ(s.request("GET", "/api/health").status, 200);
	CHECK_EQ(status_of(s.raw(request_line("GET", "/api/health/"))), "HTTP/1.1 404");
	CHECK_EQ(status_of(s.raw(request_line("GET", "//api/health"))), "HTTP/1.1 404");
	CHECK_EQ(status_of(s.raw(request_line("POST", "/api/health"))), "HTTP/1.1 404");
}

TEST(server_raw_target, "サーバ: ctx.target は受け取ったままのターゲットで、query_first は最初の値を返す") {
	HttpServerOptions options;
	options.routes = {
		{ "GET", "/t/{name}", [](RequestContext& ctx) -> Reply {
			return Json::object({
				{ "target", ctx.target }, { "path", ctx.path }, { "name", ctx.params.at("name") },
				{ "first", *ctx.query_first("b") }, { "merged", ctx.query.at("b") },
			});
		} },
	};
	Server s(std::move(options));

	const Json body = Json::parse(body_of(s.raw(request_line("GET", "/t/%41?b=1&b=2&c=%2B"))));
	CHECK_EQ(body.at("target").as_string(), "/t/%41?b=1&b=2&c=%2B");
	CHECK_EQ(body.at("path").as_string(), "/t/%41");
	CHECK_EQ(body.at("name").as_string(), "A");
	CHECK_EQ(body.at("first").as_string(), "1");
	CHECK_EQ(body.at("merged").as_string(), "2");	//ctx.query は従来どおり後勝ち
}

TEST(server_route_body_limit, "サーバ: ルートごとの本文上限を本文を読む前に判定し、超過の応答を差し替えられる") {
	std::atomic<int> handled{0};
	HttpServerOptions options;
	options.max_body_bytes = 1024;
	options.body_too_large = [](const RequestHead&) { return json(Json::object({ { "error", "too_large" } }), 413); };
	options.routes = {
		RouteDef("POST", "/small", [&](RequestContext& ctx) -> Reply {
			++handled;
			return "got:" + ctx.body;
		}).with_body_limit(8, [](const RequestHead&) { return json(Json::object({ { "error", "入力が大きすぎます" } }), 413); }),
		RouteDef("POST", "/server-hook", [&](RequestContext&) -> Reply {
			++handled;
			return "ok";
		}).with_body_limit(4),
		{ "POST", "/plain", [&](RequestContext&) -> Reply {
			++handled;
			return "ok";
		} },
	};
	Server s(std::move(options));

	CHECK_EQ(s.request("POST", "/small", "12345678").body, "got:12345678");

	const std::string over = s.raw(request_line("POST", "/small", "", "123456789"));
	CHECK_EQ(status_of(over), "HTTP/1.1 413");
	CHECK(Json::parse(body_of(over)) == Json::object({ { "error", "入力が大きすぎます" } }));
	CHECK(header_of(over, "connection") == std::optional<std::string>("close"));

	//本文を送らずに大きな Content-Length だけを送っても、すぐ 413 が返る (本文を待たない)
	const auto started = std::chrono::steady_clock::now();
	const std::string early = s.raw("POST /small HTTP/1.1\r\nHost: x\r\nContent-Length: 100000\r\n\r\n", 3000);
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
	CHECK_EQ(status_of(early), "HTTP/1.1 413");
	CHECK(ms < 2000);

	//ルートに差し替えが無ければサーバーの差し替え。上限の無いルートは max_body_bytes
	CHECK_EQ(body_of(s.raw(request_line("POST", "/server-hook", "", "12345"))), "{\"error\":\"too_large\"}");
	CHECK_EQ(status_of(s.raw(request_line("POST", "/plain", "", std::string(1025, 'x')))), "HTTP/1.1 413");
	CHECK_EQ(s.request("POST", "/plain", std::string(1024, 'x')).status, 200);
	CHECK_EQ(handled.load(), 2);
}

TEST(server_route_body_cap, "サーバ: ルートの上限は max_route_body_bytes まで上げられ、上限の無いルートは max_body_bytes のまま。超える設定は例外") {
	const auto bytes_of = [](RequestContext& ctx) -> Reply { return Json::object({ { "bytes", Json(ctx.body.size()) } }); };
	HttpServerOptions options;
	options.max_body_bytes = 64;
	options.max_route_body_bytes = 4096;
	options.routes = {
		RouteDef("POST", "/photo", bytes_of).with_body_limit(4096),
		{ "POST", "/plain", bytes_of },
		{ "GET", "/get", bytes_of },
	};
	Server s(std::move(options));

	//大きな本文を受けるのは上限を書いた経路だけ
	CHECK_EQ(s.request("POST", "/photo", std::string(4096, 'x')).body, "{\"bytes\":4096}");
	CHECK_EQ(status_of(s.raw(request_line("POST", "/photo", "", std::string(4097, 'x')))), "HTTP/1.1 413");
	CHECK_EQ(status_of(s.raw(request_line("POST", "/plain", "", std::string(65, 'x')))), "HTTP/1.1 413");
	CHECK_EQ(status_of(s.raw(request_line("GET", "/get", "", std::string(65, 'x')))), "HTTP/1.1 413");
	CHECK_EQ(status_of(s.raw(request_line("POST", "/none", "", std::string(65, 'x')))), "HTTP/1.1 413");	//表に無い要求も既定の上限
	CHECK_EQ(s.request("POST", "/plain", std::string(64, 'x')).body, "{\"bytes\":64}");

	//GET の本文は溜めずに読み捨ててハンドラへ進み (ctx.body は従来どおり空)、同じ接続の次の要求へ進む
	const std::string pipelined = s.raw(
		"GET /get HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\nhello"
		"GET /get HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
	const std::string empty = "{\"bytes\":0}";
	const std::size_t first = pipelined.find(empty);
	CHECK(first != std::string::npos);
	CHECK(first != std::string::npos && pipelined.find(empty, first + empty.size()) != std::string::npos);

	//最大値を超える経路は黙って切らずに例外。set_routes は前の表のまま
	CHECK_THROWS(s.http->set_routes({ RouteDef("POST", "/photo", bytes_of).with_body_limit(4097) }));
	CHECK_EQ(s.request("POST", "/photo", std::string(4096, 'x')).status, 200);

	LoopThread lt;
	HttpServerOptions over;
	over.max_body_bytes = 64;
	over.max_route_body_bytes = 128;
	over.routes = { RouteDef("POST", "/x", bytes_of).with_body_limit(129) };
	CHECK_THROWS(HttpServer(lt.loop(), std::move(over)));
	//max_route_body_bytes が無ければ最大値は max_body_bytes
	HttpServerOptions unset;
	unset.max_body_bytes = 64;
	unset.routes = { RouteDef("POST", "/x", bytes_of).with_body_limit(65) };
	CHECK_THROWS(HttpServer(lt.loop(), std::move(unset)));
	HttpServerOptions below;
	below.max_body_bytes = 64;
	below.max_route_body_bytes = 32;
	CHECK_THROWS(HttpServer(lt.loop(), std::move(below)));
	HttpServerOptions equal;
	equal.max_body_bytes = 64;
	equal.routes = { RouteDef("POST", "/x", bytes_of).with_body_limit(64) };
	HttpServer accepted(lt.loop(), std::move(equal));
	accepted.close();
}

TEST(server_admit, "サーバ: 受付判定は本文を読む前に断れ、ctx.state をハンドラへ引き継ぐ") {
	std::atomic<int> handled{0};
	std::atomic<int> admitted{0};
	std::atomic<bool> body_was_empty{true};
	HttpServerOptions options;
	options.admit = [&](RequestContext& ctx) -> std::optional<Reply> {
		++admitted;
		if (!ctx.body.empty()) body_was_empty = false;
		if (ctx.route->meta.at("public").as_bool()) return std::nullopt;
		const std::string key = ctx.headers.get("x-key");
		if (key == "boom") throw std::runtime_error("admit boom");
		if (key != "ok") return json(Json::object({ { "error", "unauthorized" } }), 401);
		ctx.state.set("user", "alice");
		return std::nullopt;
	};
	options.internal_error = [](const RequestHead&) { return json(Json::object({ { "error", "internal" } }), 500); };
	options.routes = {
		{ "POST", "/upload", [&](RequestContext& ctx) -> Reply {
			++handled;
			return Json::object({ { "user", ctx.state.at("user") }, { "bytes", Json(ctx.body.size()) } });
		} },
		{ "GET", "/public", [](RequestContext&) -> Reply { return "public"; }, Json::object({ { "public", true } }) },
	};
	Server s(std::move(options));

	//鍵が無ければ、本文 (500 KB と宣言して送らない) を待たずに 401。本文の残りがあるので接続は閉じる
	const std::string refused = s.raw("POST /upload HTTP/1.1\r\nHost: x\r\nContent-Length: 500000\r\n\r\n", 3000);
	CHECK_EQ(status_of(refused), "HTTP/1.1 401");
	CHECK_EQ(body_of(refused), "{\"error\":\"unauthorized\"}");
	CHECK(header_of(refused, "connection") == std::optional<std::string>("close"));

	const FetchResponse ok = s.request("POST", "/upload", "abc", { { "X-Key", "ok" } });
	CHECK_EQ(ok.status, 200);
	CHECK(Json::parse(ok.body) == Json::object({ { "user", "alice" }, { "bytes", 3 } }));

	const FetchResponse boom = s.request("POST", "/upload", "", { { "X-Key", "boom" } });
	CHECK_EQ(boom.status, 500);
	CHECK_EQ(boom.body, "{\"error\":\"internal\"}");
	CHECK(s.logged("admit failed"));

	CHECK_EQ(s.request("GET", "/public").body, "public");
	const int before = admitted.load();
	CHECK_EQ(s.request("GET", "/nothing").status, 404);
	CHECK_EQ(admitted.load(), before);	//表に無い要求には呼ばない
	CHECK_EQ(handled.load(), 1);
	CHECK(body_was_empty.load());
}

TEST(server_admit_before_body_limit, "サーバ: 受付判定はルートの本文上限より先に呼び、上限を超える要求も認証で断り、流量制限で数える") {
	//GPS チェックインの順 (requireAuth → レート制限 → bodyLimit) を admit とルートの上限で組む
	std::atomic<int> counted{0};
	std::atomic<int> handled{0};
	HttpServerOptions options;
	options.admit = [&](RequestContext& ctx) -> std::optional<Reply> {
		if (ctx.headers.get("authorization") != "Bearer ok") return json(Json::object({ { "error", "unauthorized" } }), 401);
		if (++counted > 3) return json(Json::object({ { "error", "rate_limited" } }), 429);
		return std::nullopt;
	};
	options.routes = {
		RouteDef("POST", "/api/checkin/gps", [&](RequestContext& ctx) -> Reply {
			++handled;
			return Json::object({ { "bytes", Json(ctx.body.size()) } });
		}).with_body_limit(16, [](const RequestHead&) { return json(Json::object({ { "error", "photo_invalid" } }), 413); }),
	};
	Server s(std::move(options));
	const auto gps = [](const std::string& headers) {
		return "POST /api/checkin/gps HTTP/1.1\r\nHost: x\r\n" + headers + "Content-Length: 100000\r\n\r\n";
	};

	//資格の無い大きな要求は 413 ではなく 401 (本文は待たず、残りがあるので閉じる)。流量制限には数えない
	const std::string anonymous = s.raw(gps(""));
	CHECK_EQ(status_of(anonymous), "HTTP/1.1 401");
	CHECK_EQ(body_of(anonymous), "{\"error\":\"unauthorized\"}");
	CHECK(header_of(anonymous, "connection") == std::optional<std::string>("close"));
	CHECK_EQ(counted.load(), 0);

	//資格のある大きな要求は受付判定を通って数えられ、ルートの 413 になる
	const std::string oversized = s.raw(gps("Authorization: Bearer ok\r\n"));
	CHECK_EQ(status_of(oversized), "HTTP/1.1 413");
	CHECK_EQ(body_of(oversized), "{\"error\":\"photo_invalid\"}");
	CHECK_EQ(counted.load(), 1);

	CHECK_EQ(s.request("POST", "/api/checkin/gps", "12345", { { "Authorization", "Bearer ok" } }).body, "{\"bytes\":5}");
	CHECK_EQ(status_of(s.raw(gps("Authorization: Bearer ok\r\n"))), "HTTP/1.1 413");
	//上限を超えた要求も数えたので、4 回目は大きさに関係なく 429
	const std::string limited = s.raw(gps("Authorization: Bearer ok\r\n"));
	CHECK_EQ(status_of(limited), "HTTP/1.1 429");
	CHECK_EQ(body_of(limited), "{\"error\":\"rate_limited\"}");
	CHECK_EQ(counted.load(), 4);
	CHECK_EQ(handled.load(), 1);
}

TEST(server_merge_body_opt_out, "サーバ: without_body_merge のルートはボディを ctx.query へ足さない") {
	HttpServerOptions options;
	options.routes = {
		RouteDef("POST", "/raw", [](RequestContext& ctx) -> Reply {
			return Json::object({ { "has_a", Json(ctx.query.find("a") != nullptr) }, { "body", ctx.body } });
		}).without_body_merge(),
		{ "POST", "/merged", [](RequestContext& ctx) -> Reply { return Json::object({ { "has_a", Json(ctx.query.find("a") != nullptr) } }); } },
	};
	Server s(std::move(options));

	CHECK(Json::parse(s.request("POST", "/raw?q=1", "a=1&b=2").body) == Json::object({ { "has_a", false }, { "body", "a=1&b=2" } }));
	CHECK(Json::parse(s.request("POST", "/merged", "a=1").body) == Json::object({ { "has_a", true } }));
}

TEST(server_not_found_reply, "サーバ: 未一致の応答を差し替えられ、ミドルウェアは通らず、本文を読み捨てて接続を続ける") {
	std::atomic<int> middleware_calls{0};
	HttpServerOptions options;
	options.middlewares.push_back([&](RequestContext&, const Next& next) -> Reply {
		++middleware_calls;
		return next();
	});
	options.not_found = [](const RequestHead& head) -> Reply {
		if (head.target.rfind("/api/", 0) == 0) return json(Json::object({ { "error", "not_found" } }), 404);
		return text("nope", 404);
	};
	options.routes = { { "GET", "/ok", [](RequestContext&) -> Reply { return "ok"; } } };
	Server s(std::move(options));

	const FetchResponse api = s.request("GET", "/api/x");
	CHECK_EQ(api.status, 404);
	CHECK_EQ(api.body, "{\"error\":\"not_found\"}");
	CHECK_EQ(s.request("GET", "/x").body, "nope");
	CHECK_EQ(middleware_calls.load(), 0);

	//表に無い要求の本文は溜めずに読み捨て、同じ接続の次の要求へ進む
	const std::string raw = s.raw(
		"POST /nothing HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\nhello"
		"GET /ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
	const std::size_t first = raw.find("HTTP/1.1 404");
	const std::size_t second = raw.find("HTTP/1.1 200");
	CHECK(first != std::string::npos && second != std::string::npos && first < second);
	CHECK(raw.find("connection: keep-alive") < second);
	CHECK_EQ(middleware_calls.load(), 1);
}

TEST(server_internal_error_reply, "サーバ: 例外・応答ヘッダの不正に返す 500 を差し替えられ、差し替えが壊れていれば既定に戻す") {
	HttpServerOptions options;
	options.internal_error = [](const RequestHead& head) -> Reply {
		return json(Json::object({ { "error", "internal" }, { "path", head.target } }), 500);
	};
	options.routes = {
		{ "GET", "/boom", [](RequestContext&) -> Reply { throw std::runtime_error("boom"); } },
		{ "GET", "/bad-header", [](RequestContext&) -> Reply { return text("x", 200, { { "x-bad", "a\r\nb" } }); } },
	};
	Server s(std::move(options));

	const FetchResponse boom = s.request("GET", "/boom?q=1");
	CHECK_EQ(boom.status, 500);
	CHECK(Json::parse(boom.body) == Json::object({ { "error", "internal" }, { "path", "/boom?q=1" } }));
	const FetchResponse bad = s.request("GET", "/bad-header");
	CHECK_EQ(bad.status, 500);
	CHECK_EQ(Json::parse(bad.body).at("error").as_string(), "internal");
	CHECK(s.logged("handler failed"));

	HttpServerOptions broken;
	broken.internal_error = [](const RequestHead&) -> Reply { return text("x", 500, { { "x-bad", "a\nb" } }); };
	broken.not_found = [](const RequestHead&) -> Reply { throw std::runtime_error("builder bug"); };
	broken.routes = { { "GET", "/boom", [](RequestContext&) -> Reply { throw std::runtime_error("boom"); } } };
	Server b(std::move(broken));
	const FetchResponse fallback = b.request("GET", "/boom");
	CHECK_EQ(fallback.status, 500);
	CHECK_EQ(fallback.body, "internal error.");
	const FetchResponse missing = b.request("GET", "/none");
	CHECK_EQ(missing.status, 404);
	CHECK_EQ(missing.body, "not found.");
	CHECK(b.logged("reply builder failed"));

	//差し替えが送れない見出しを入れたら、内部エラー (500) ではなく、その差し替えの既定の応答に戻す
	HttpServerOptions bad_headers;
	bad_headers.max_body_bytes = 4;
	bad_headers.not_found = [](const RequestHead&) -> Reply { return text("x", 404, { { "x-bad", "a\r\nb" } }); };
	bad_headers.body_too_large = [](const RequestHead&) -> Reply { return text("x", 413, { { "bad name", "v" } }); };
	bad_headers.internal_error = [](const RequestHead&) -> Reply { return json(Json::object({ { "error", "internal" } }), 500); };
	bad_headers.routes = { { "POST", "/upload", [](RequestContext&) -> Reply { return "ok"; } } };
	Server h(std::move(bad_headers));
	const std::string not_found = h.raw(request_line("GET", "/none"));
	CHECK_EQ(status_of(not_found), "HTTP/1.1 404");
	CHECK_EQ(body_of(not_found), "not found.");
	const std::string too_large = h.raw(request_line("POST", "/upload", "", "12345"));
	CHECK_EQ(status_of(too_large), "HTTP/1.1 413");
	CHECK_EQ(body_of(too_large), "payload too large.");
	CHECK(h.logged("reply builder failed"));
}

namespace {

//ワーカー 1 本と待ち行列の 1 件を埋めてから、溢れる要求を 1 つの接続で 2 回送って受け取った全体を返す
struct BusyResult {
	std::string raw;
	int entered = 0;	//ミドルウェアへ入った要求の数 (溢れた要求は数えない)
	bool logged = false;
};

BusyResult overflow(HttpServerOptions options) {
	std::atomic<bool> release{false};
	std::atomic<int> entered{0};
	options.worker_threads = 1;
	options.max_pending = 1;
	options.middlewares = { [&entered](RequestContext&, const Next& next) -> Reply {
		++entered;
		return next();
	} };
	options.routes = { { "POST", "/wait", [&release](RequestContext&) -> Reply {
		while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(2));
		return "done";
	} } };
	Server s(std::move(options));

	BusyResult out;
	std::thread first([&s] { s.request("POST", "/wait"); });
	const bool blocked = testing::wait_until([&entered] { return entered == 1; });
	//続く 2 件は、片方が待ち行列に入り、もう片方が溢れる。溢れた 503 が返れば、行列は埋まっている
	std::atomic<int> refused{0};
	std::vector<std::thread> rest;
	for (int i = 0; i < 2; ++i) {
		rest.emplace_back([&s, &refused] {
			if (s.request("POST", "/wait").status == 503) ++refused;
		});
	}
	const bool full = blocked && testing::wait_until([&refused] { return refused == 1; });
	if (full) {
		const std::string body = "{\"n\":1}";
		const std::string head = "POST /wait?q=1 HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
		out.raw = s.raw(head + "\r\n" + body + head + "Connection: close\r\n\r\n" + body);
	}
	out.entered = entered;
	out.logged = s.logged("reply builder failed");
	release = true;
	first.join();
	for (std::thread& t : rest) t.join();
	return out;
}

std::size_t occurrences(const std::string& text, const std::string& part) {
	std::size_t count = 0;
	for (std::size_t pos = text.find(part); pos != std::string::npos; pos = text.find(part, pos + part.size())) ++count;
	return count;
}

}

TEST(server_busy_reply, "サーバ: ワーカー待ちが溢れたときの応答を JSON に替えられ、壊れた差し替えは 503 の既定に戻す") {
	HttpServerOptions options;
	options.cors = CorsOptions();
	options.server_busy = [](const RequestHead& head) -> Reply {
		return json(Json::object({ { "error", "busy" }, { "path", head.target } }), 503, { { "retry-after", "1" } });
	};
	const BusyResult replaced = overflow(std::move(options));
	//溢れた後も接続を続け、同じ接続の次の要求にも同じ形で答える
	CHECK_EQ(occurrences(replaced.raw, "HTTP/1.1 503"), 2u);
	CHECK_EQ(occurrences(replaced.raw, R"({"error":"busy","path":"/wait?q=1"})"), 2u);
	CHECK_EQ(occurrences(replaced.raw, "retry-after: 1"), 2u);
	CHECK_EQ(occurrences(replaced.raw, "content-type: application/json"), 2u);
	CHECK_EQ(occurrences(replaced.raw, "access-control-allow-origin: *"), 2u);
	CHECK_EQ(replaced.entered, 1);
	CHECK(!replaced.logged);

	const BusyResult standard = overflow(HttpServerOptions());
	CHECK_EQ(occurrences(standard.raw, "HTTP/1.1 503"), 2u);
	CHECK_EQ(occurrences(standard.raw, "server busy."), 2u);

	HttpServerOptions throwing;
	throwing.server_busy = [](const RequestHead&) -> Reply { throw std::runtime_error("builder bug"); };
	const BusyResult thrown = overflow(std::move(throwing));
	CHECK_EQ(occurrences(thrown.raw, "HTTP/1.1 503"), 2u);
	CHECK_EQ(occurrences(thrown.raw, "server busy."), 2u);
	CHECK(thrown.logged);

	HttpServerOptions bad_header;
	bad_header.server_busy = [](const RequestHead&) -> Reply { return text("x", 503, { { "x-bad", "a\r\nb" } }); };
	const BusyResult bad = overflow(std::move(bad_header));
	CHECK_EQ(occurrences(bad.raw, "HTTP/1.1 503"), 2u);
	CHECK_EQ(occurrences(bad.raw, "server busy."), 2u);
	CHECK(bad.logged);
}

TEST(server_cors, "サーバ: CORS は全応答に Allow-Origin を付け、表にあるパスへの OPTIONS に 204 で答える") {
	HttpServerOptions options;
	options.cors = CorsOptions();
	options.cors->allow_methods = { "GET", "POST", "PATCH", "DELETE", "OPTIONS" };
	options.cors->max_request_headers = 3;
	options.max_body_bytes = 16;
	options.max_header_bytes = 512;
	options.routes = {
		{ "GET", "/api/items", [](RequestContext&) -> Reply { return json(Json::array({})); } },
		{ "POST", "/api/items/{id:number}", [](RequestContext&) -> Reply { return Reply::no_content(); } },
		{ "GET", "/boom", [](RequestContext&) -> Reply { throw std::runtime_error("boom"); } },
		{ "OPTIONS", "/custom", [](RequestContext&) -> Reply { return "custom"; } },
	};
	Server s(std::move(options));
	const auto origin_of = [](const std::string& raw) { return header_of(raw, "access-control-allow-origin"); };
	const std::optional<std::string> star("*");

	const std::string ok = s.raw(request_line("GET", "/api/items"));
	CHECK_EQ(status_of(ok), "HTTP/1.1 200");
	CHECK(origin_of(ok) == star);
	CHECK(!header_of(ok, "vary").has_value());	//"*" には Vary: Origin を付けない

	const std::string missing = s.raw(request_line("GET", "/none"));
	CHECK_EQ(status_of(missing), "HTTP/1.1 404");
	CHECK(origin_of(missing) == star);
	const std::string too_large = s.raw(request_line("POST", "/api/items/1", "", std::string(17, 'x')));
	CHECK_EQ(status_of(too_large), "HTTP/1.1 413");
	CHECK(origin_of(too_large) == star);
	const std::string boom = s.raw(request_line("GET", "/boom"));
	CHECK_EQ(status_of(boom), "HTTP/1.1 500");
	CHECK(origin_of(boom) == star);
	const std::string header_too_large = s.raw(request_line("GET", "/api/items", "X-Big: " + std::string(600, 'a') + "\r\n"));
	CHECK_EQ(status_of(header_too_large), "HTTP/1.1 431");
	CHECK(origin_of(header_too_large) == star);

	const std::string preflight = s.raw(request_line("OPTIONS", "/api/items/5",
		"Origin: https://app.example\r\nAccess-Control-Request-Method: POST\r\nAccess-Control-Request-Headers: Content-Type , X-Token\r\n"));
	CHECK_EQ(status_of(preflight), "HTTP/1.1 204");
	CHECK(origin_of(preflight) == star);
	CHECK(header_of(preflight, "access-control-allow-methods") == std::optional<std::string>("GET,POST,PATCH,DELETE,OPTIONS"));
	CHECK(header_of(preflight, "access-control-allow-headers") == std::optional<std::string>("Content-Type,X-Token"));
	CHECK(header_of(preflight, "vary") == std::optional<std::string>("Access-Control-Request-Headers"));
	CHECK(!header_of(preflight, "content-length").has_value());
	CHECK(!header_of(preflight, "content-type").has_value());
	CHECK(!header_of(preflight, "access-control-max-age").has_value());

	//要求ヘッダが無ければ Allow-Headers も Vary も付けない。同名ヘッダは連結して読む
	const std::string bare = s.raw(request_line("OPTIONS", "/api/items"));
	CHECK_EQ(status_of(bare), "HTTP/1.1 204");
	CHECK(!header_of(bare, "access-control-allow-headers").has_value());
	CHECK(!header_of(bare, "vary").has_value());
	const std::string split = s.raw(request_line("OPTIONS", "/api/items",
		"Access-Control-Request-Headers: a\r\nAccess-Control-Request-Headers: b\r\n"));
	CHECK(header_of(split, "access-control-allow-headers") == std::optional<std::string>("a,b"));
	//要素数が上限を超えたら返さない (preflight は通らない側に倒す)
	const std::string many = s.raw(request_line("OPTIONS", "/api/items", "Access-Control-Request-Headers: a,b,c,d\r\n"));
	CHECK_EQ(status_of(many), "HTTP/1.1 204");
	CHECK(!header_of(many, "access-control-allow-headers").has_value());

	//表に無いパスの OPTIONS は 404。OPTIONS を明示した行は preflight より先に使う
	const std::string unknown = s.raw(request_line("OPTIONS", "/none"));
	CHECK_EQ(status_of(unknown), "HTTP/1.1 404");
	CHECK(origin_of(unknown) == star);
	const std::string custom = s.raw(request_line("OPTIONS", "/custom"));
	CHECK_EQ(status_of(custom), "HTTP/1.1 200");
	CHECK_EQ(body_of(custom), "custom");
	CHECK(origin_of(custom) == star);

	HttpServerOptions fixed;
	fixed.cors = CorsOptions();
	fixed.cors->allow_origin = "https://app.example";
	fixed.routes = { { "GET", "/x", [](RequestContext&) -> Reply { return "x"; } } };
	Server f(std::move(fixed));
	const std::string plain = f.raw(request_line("GET", "/x"));
	CHECK(origin_of(plain) == std::optional<std::string>("https://app.example"));
	CHECK(header_of(plain, "vary") == std::optional<std::string>("Origin"));
	const std::string fixed_preflight = f.raw(request_line("OPTIONS", "/x", "Access-Control-Request-Headers: x-a\r\n"));
	CHECK(header_of(fixed_preflight, "vary") == std::optional<std::string>("Origin, Access-Control-Request-Headers"));
	CHECK(header_of(fixed_preflight, "access-control-allow-methods") == std::optional<std::string>("GET,HEAD,PUT,POST,DELETE,PATCH"));

	HttpServerOptions invalid;
	invalid.cors = CorsOptions();
	invalid.cors->allow_origin = "a\r\nb";
	LoopThread lt;
	CHECK_THROWS(HttpServer(lt.loop(), std::move(invalid)));
}

TEST(server_watch_client_close, "サーバ: watch_client_close なら実行中のハンドラが相手の切断を知れる") {
	std::atomic<bool> started{false};
	std::atomic<bool> saw_disconnect{false};
	HttpServerOptions options;
	options.watch_client_close = true;
	options.routes = { { "GET", "/wait", [&](RequestContext& ctx) -> Reply {
		started = true;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (!ctx.client_disconnected() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		saw_disconnect = ctx.client_disconnected();
		return "late";
	} } };
	Server s(std::move(options));

	const socket_t fd = connect_tcp("127.0.0.1", s.port, 2000);
	send_all(fd, "GET /wait HTTP/1.1\r\nHost: x\r\n\r\n");
	CHECK(testing::wait_until([&] { return started.load(); }));
	close_socket(fd);
	CHECK(testing::wait_until([&] { return saw_disconnect.load(); }, 3000));
}

TEST(server_disconnect_on_close, "サーバ: 既定でも、サーバーが接続を閉じたら実行中のハンドラに切断の印が立つ") {
	std::atomic<bool> started{false};
	std::atomic<bool> saw_disconnect{false};
	HttpServerOptions options;
	options.routes = { { "GET", "/wait", [&](RequestContext& ctx) -> Reply {
		started = true;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (!ctx.client_disconnected() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		saw_disconnect = ctx.client_disconnected();
		return "late";
	} } };
	Server s(std::move(options));

	std::thread client([&] { s.raw("GET /wait HTTP/1.1\r\nHost: x\r\n\r\n", 5000); });
	CHECK(testing::wait_until([&] { return started.load(); }));
	const auto t0 = std::chrono::steady_clock::now();
	s.http->close();	//実行中のハンドラが終わるまで待つ。印を見て早く抜けるはず
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	client.join();
	CHECK(saw_disconnect.load());
	CHECK(ms < 2500);
}

TEST(server_local_addr, "サーバ: ctx.local_addr は、接続を受けたこちら側のアドレスになる") {
	HttpServerOptions options;
	options.routes = { { "GET", "/addr", [](RequestContext& ctx) -> Reply { return ctx.local_addr; } } };
	Server s(std::move(options), "0.0.0.0");
	CHECK_EQ(body_of(s.raw(request_line("GET", "/addr"))), "127.0.0.1");

	//同じ待ち受けへ別のアドレスで届く (127.0.0.0/8 の残りを使えない環境では確かめられない)
	const auto other = raw_exchange_at("127.0.0.2", s.port, request_line("GET", "/addr"));
	if (other) CHECK_EQ(body_of(*other), "127.0.0.2");
}

TEST(server_listen_any, "サーバ: \"0.0.0.0\" は全 IPv4、\"::\" は IPv4 も受けるデュアルスタックで待ち受ける") {
	const auto make_options = [] {
		HttpServerOptions options;
		options.routes = { { "GET", "/addr", [](RequestContext& ctx) -> Reply { return ctx.remote_addr; } } };
		return options;
	};
	Server v4(make_options(), "0.0.0.0");
	const std::string via_v4 = v4.raw(request_line("GET", "/addr"));
	CHECK_EQ(status_of(via_v4), "HTTP/1.1 200");
	CHECK_EQ(body_of(via_v4), "127.0.0.1");

	std::unique_ptr<Server> v6;
	try {
		v6 = std::make_unique<Server>(make_options(), "::");
	} catch (const std::runtime_error&) {
		return;	//IPv6 の無い環境では確かめられない
	}
	//IPv4 のループバックから届く (相手のアドレスは IPv4 射影の形になる)
	const std::string mapped = v6->raw(request_line("GET", "/addr"));
	CHECK_EQ(status_of(mapped), "HTTP/1.1 200");
	CHECK(body_of(mapped) == "::ffff:127.0.0.1" || body_of(mapped) == "127.0.0.1");

	const auto via_v6 = raw_exchange_at("::1", v6->port, request_line("GET", "/addr"));
	if (!via_v6) return;	//IPv6 のループバックが無い環境
	CHECK_EQ(status_of(*via_v6), "HTTP/1.1 200");
	CHECK_EQ(body_of(*via_v6), "::1");
}

TEST(server_head_rejection, "サーバ: 想定外の Host の HEAD には、421 を本文なしで返す") {
	HttpServerOptions options;
	options.allowed_hosts = { "localhost" };
	options.routes = { { "GET", "/", [](RequestContext&) -> Reply { return "root"; } } };
	LoopThread lt;
	HttpServer server(lt.loop(), std::move(options));
	const int port = server.listen(0);
	const std::string head = testing::raw_exchange(port, "HEAD / HTTP/1.1\r\nHost: other\r\n\r\n");
	CHECK(head.find("HTTP/1.1 421 ") == 0);
	CHECK(head.size() >= 4 && head.compare(head.size() - 4, 4, "\r\n\r\n") == 0);
	const std::string get = testing::raw_exchange(port, "GET / HTTP/1.1\r\nHost: other\r\n\r\n");
	CHECK(get.find("misdirected request.") != std::string::npos);
	server.close();
}
