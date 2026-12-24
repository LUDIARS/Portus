// Domain: http-server
//HttpServer::drain (正常停止): 待ち受けをやめ、処理中の応答を送り切ってから閉じる。期限を過ぎたら残りを閉じる
#include "portus/http.hpp"
#include "portus/http_websocket.hpp"
#include "test.hpp"

#include <memory>

using namespace portus;

namespace {

struct Server {
	LoopThread lt;
	std::unique_ptr<HttpServer> http;
	int port = 0;

	explicit Server(HttpServerOptions options) {
		http = std::make_unique<HttpServer>(lt.loop(), std::move(options));
		port = http->listen(0);
	}
	~Server() { http->close(); }
};

//"/ws" を誰でも受ける WebSocket の設定
HttpServerOptions websocket_options() {
	HttpServerOptions options;
	options.routes = { { "GET", "/ok", [](RequestContext&) -> Reply { return "ok"; } } };
	WebSocketUpgradeOptions ws;
	ws.authorize = [](const RequestHead&, std::string_view) -> std::optional<Json> { return Json::object(); };
	ws.on_connection = [](const std::shared_ptr<WebSocket>&, const RequestHead&, const Json&) {};
	options.websocket_upgrade = std::move(ws);
	return options;
}

const char* const kUpgradeRequest =
	"GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
	"Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";

//サーバーが送る 1001 の close フレーム (マスクなし)
std::string going_away_frame() {
	return encode_frame(Opcode::Close, std::string("\x03\xE9", 2) + "server shutting down", false);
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

//needle が届くか、相手が閉じるか、期限まで読む。eof には相手が閉じたかを入れる
std::string read_for(socket_t fd, const std::string& needle, int timeout_ms, bool* eof) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	std::string out;
	char buf[4096];
	*eof = false;
	while (std::chrono::steady_clock::now() < deadline) {
		if (!needle.empty() && out.find(needle) != std::string::npos) break;
		const long n = socket_recv(fd, buf, sizeof(buf));
		if (n > 0) {
			out.append(buf, static_cast<std::size_t>(n));
			continue;
		}
		if (n == 0 || !last_error_would_block()) {
			*eof = true;
			break;
		}
		wait_socket(fd, kRead, 20);
	}
	return out;
}

}

TEST(server_drain_finishes_in_flight, "サーバ停止: drain は待ち受けをやめ、待機中の接続を閉じ、処理中の要求には connection: close で応答を送り切る") {
	std::atomic<bool> started{false};
	HttpServerOptions options;
	options.routes = {
		{ "GET", "/slow", [&](RequestContext&) -> Reply {
			started = true;
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			return "slow-done";
		} },
		{ "GET", "/fast", [](RequestContext&) -> Reply { return "fast"; } },
	};
	Server s(std::move(options));

	//応答を受け取った後、次の要求を待っているだけの keep-alive 接続
	const socket_t idle = connect_tcp("127.0.0.1", s.port, 2000);
	send_all(idle, "GET /fast HTTP/1.1\r\nHost: x\r\n\r\n");
	bool eof = false;
	CHECK(read_for(idle, "fast", 3000, &eof).find("connection: keep-alive") != std::string::npos);

	std::string slow;
	std::thread client([&] { slow = testing::raw_exchange(s.port, "GET /slow HTTP/1.1\r\nHost: x\r\n\r\n", 5000); });
	CHECK(testing::wait_until([&] { return started.load(); }));

	std::atomic<bool> drained{false};
	std::atomic<bool> on_loop{false};
	s.http->drain(3000, [&] {
		on_loop = s.lt.loop().in_loop_thread();
		drained = true;
	});
	read_for(idle, "", 2000, &eof);
	close_socket(idle);
	CHECK(eof);	//待っていただけの接続はすぐ閉じる
	CHECK_THROWS(connect_tcp("127.0.0.1", s.port, 500));	//新しい接続は受けない

	client.join();
	CHECK(slow.find("slow-done") != std::string::npos);
	CHECK(slow.find("connection: close") != std::string::npos);
	CHECK(testing::wait_until([&] { return drained.load(); }, 3000));
	CHECK(on_loop.load());
}

TEST(server_drain_deadline, "サーバ停止: drain の期限を過ぎたら残りの接続を閉じ、実行中のハンドラには切断の印が立つ") {
	std::atomic<bool> started{false};
	std::atomic<bool> saw_disconnect{false};
	HttpServerOptions options;
	options.routes = { { "GET", "/stuck", [&](RequestContext& ctx) -> Reply {
		started = true;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (!ctx.client_disconnected() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
		saw_disconnect = ctx.client_disconnected();
		return "never sent";
	} } };
	Server s(std::move(options));

	std::string raw = "unset";
	std::thread client([&] { raw = testing::raw_exchange(s.port, "GET /stuck HTTP/1.1\r\nHost: x\r\n\r\n", 5000); });
	CHECK(testing::wait_until([&] { return started.load(); }));

	std::atomic<bool> drained{false};
	const auto t0 = std::chrono::steady_clock::now();
	s.http->drain(100, [&] { drained = true; });
	CHECK(testing::wait_until([&] { return drained.load(); }, 2000));
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	CHECK(ms < 1500);

	client.join();
	CHECK_EQ(raw, "");	//期限で閉じた接続には応答を送らない
	CHECK(testing::wait_until([&] { return saw_disconnect.load(); }, 3000));
}

TEST(server_drain_idempotent, "サーバ停止: 接続が無ければすぐ終わり、2 回目・close 後の drain にも終わりを知らせる") {
	HttpServerOptions options;
	options.routes = { { "GET", "/ok", [](RequestContext&) -> Reply { return "ok"; } } };
	Server s(std::move(options));

	std::atomic<int> calls{0};
	s.http->drain(1000, [&] { ++calls; });
	CHECK(testing::wait_until([&] { return calls.load() == 1; }));
	s.http->drain(1000, [&] { ++calls; });
	CHECK(testing::wait_until([&] { return calls.load() == 2; }));
	s.http->close();
	s.http->drain(1000, [&] { ++calls; });
	CHECK(testing::wait_until([&] { return calls.load() == 3; }));
	CHECK_THROWS(connect_tcp("127.0.0.1", s.port, 500));
}

TEST(server_drain_waits_websocket, "サーバ停止: drain は WebSocket に 1001 を送り、相手が閉じる手順を終えるまで終わらない") {
	Server s(websocket_options());
	const socket_t fd = connect_tcp("127.0.0.1", s.port, 2000);
	send_all(fd, kUpgradeRequest);
	bool eof = false;
	CHECK(read_for(fd, "\r\n\r\n", 3000, &eof).find("HTTP/1.1 101") == 0);

	std::atomic<bool> drained{false};
	const auto t0 = std::chrono::steady_clock::now();
	s.http->drain(5000, [&] { drained = true; });
	const std::string frame = going_away_frame();
	CHECK(read_for(fd, frame, 3000, &eof).find(frame) != std::string::npos);
	CHECK(!eof);
	//HTTP の接続は無いが、WebSocket の閉じる手順が残っている間は終えない
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(!drained.load());

	//close を返すと、サーバーは送信側を閉じ、こちらが閉じたら drain が終わる
	send_all(fd, encode_frame(Opcode::Close, std::string("\x03\xE9", 2), true));
	read_for(fd, "", 3000, &eof);
	CHECK(eof);
	close_socket(fd);
	CHECK(testing::wait_until([&] { return drained.load(); }, 3000));
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	CHECK(ms < 4000);	//期限 (5000) を待たずに終わる
}

TEST(server_drain_websocket_deadline, "サーバ停止: close に応じない WebSocket は drain の期限で閉じ、停止中の新しい切り替え要求は 503") {
	Server s(websocket_options());
	const socket_t fd = connect_tcp("127.0.0.1", s.port, 2000);
	send_all(fd, kUpgradeRequest);
	bool eof = false;
	CHECK(read_for(fd, "\r\n\r\n", 3000, &eof).find("HTTP/1.1 101") == 0);

	//ヘッダ部の途中まで送ってある接続は、drain の後も要求を受け切る
	const socket_t pending = connect_tcp("127.0.0.1", s.port, 2000);
	const std::string upgrade(kUpgradeRequest);
	send_all(pending, upgrade.substr(0, 20));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));

	std::atomic<bool> drained{false};
	const auto t0 = std::chrono::steady_clock::now();
	s.http->drain(400, [&] { drained = true; });
	CHECK(read_for(fd, going_away_frame(), 3000, &eof).find(going_away_frame()) != std::string::npos);

	send_all(pending, upgrade.substr(20));
	bool pending_eof = false;
	CHECK(read_for(pending, "", 3000, &pending_eof).find("HTTP/1.1 503") == 0);
	close_socket(pending);

	//close を返さずに待つ。期限で閉じられる
	read_for(fd, "", 3000, &eof);
	CHECK(eof);
	close_socket(fd);
	CHECK(testing::wait_until([&] { return drained.load(); }, 3000));
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	CHECK(ms < 2000);	//WebSocket 自身の close 待ち (5 秒) より先に drain の期限で閉じる
}
