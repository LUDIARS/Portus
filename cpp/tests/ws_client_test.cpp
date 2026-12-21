//WebSocket クライアントの設定 (サブプロトコル・追加ヘッダ・接続の期限・受信の上限)
//  Aedilis の Cernere project WS (`Sec-WebSocket-Protocol: bearer, <project JWT>`) を、手で 101 を返すサーバで再現する
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>

#include "portus/http_message.hpp"
#include "portus/ws.hpp"
#include "test.hpp"

using namespace portus;

namespace {

const std::size_t kMaxTestBytes = 64 * 1024;
const char* const kPing = R"({"type":"ping","ts":123456})";
const char* const kPong = R"({"type":"pong","ts":123456})";
//project JWT の形 (base64url の 3 区画)。中身は検証しない
const char* const kProjectToken = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJhZWRpbGlzIn0.c2lnbmF0dXJl";

template <class T>
bool ready(std::future<T>& f, int ms = 3000) {
	return f.wait_for(std::chrono::milliseconds(ms)) == std::future_status::ready;
}

//ハンドシェイクを手で返すサーバ。1 本だけ受け付け、届いた要求のヘッダ部を残す
//  respond なら、要求の鍵から計算した Sec-WebSocket-Accept と response_headers を付けた 101 を返し、続けて after_open を送る。
//  その後はクライアントのフレームを読み続け、close が届くか相手が閉じたら切る。respond でなければ何も返さずに待つ
class HandshakeServer {
public:
	explicit HandshakeServer(std::string response_headers, std::string after_open = "", bool respond = true)
		: listener_(listen_tcp("127.0.0.1", 0)), response_headers_(std::move(response_headers)), after_open_(std::move(after_open)), respond_(respond) {
		thread_ = std::thread([this] { serve(); });
	}
	~HandshakeServer() {
		stop_ = true;
		thread_.join();
		close_socket(listener_.fd);
	}
	HandshakeServer(const HandshakeServer&) = delete;
	HandshakeServer& operator=(const HandshakeServer&) = delete;

	int port() const { return listener_.port; }
	std::string url() const { return "ws://127.0.0.1:" + std::to_string(listener_.port) + "/ws/project"; }
	std::string request() const {
		std::lock_guard<std::mutex> lock(mu_);
		return request_;
	}
	std::vector<Frame> frames() const {
		std::lock_guard<std::mutex> lock(mu_);
		return frames_;
	}

private:
	socket_t accept_one() {
		while (!stop_) {
			if (!wait_socket(listener_.fd, kRead, 20)) continue;
			const socket_t fd = accept_tcp(listener_.fd, nullptr);
			if (fd != kInvalidSocket) return fd;
		}
		return kInvalidSocket;
	}

	//少し待って届いた分を in に足す。相手が閉じた・失敗したら false (何も来なければ true のまま)
	static bool read_some(socket_t fd, std::string& in) {
		if (!wait_socket(fd, kRead, 20)) return true;
		char buf[4096];
		const long n = socket_recv(fd, buf, sizeof(buf));
		if (n > 0) {
			in.append(buf, static_cast<std::size_t>(n));
			return true;
		}
		return n < 0 && last_error_would_block();
	}

	void send_all(socket_t fd, const std::string& data) {
		std::size_t sent = 0;
		while (sent < data.size() && !stop_) {
			const long n = socket_send(fd, data.data() + sent, data.size() - sent);
			if (n > 0) sent += static_cast<std::size_t>(n);
			else if (!last_error_would_block()) return;
			else wait_socket(fd, kWrite, 20);
		}
	}

	void serve() {
		const socket_t fd = accept_one();
		if (fd == kInvalidSocket) return;
		std::string in;
		std::size_t end = std::string::npos;
		while (!stop_ && (end = in.find("\r\n\r\n")) == std::string::npos) {
			if (!read_some(fd, in)) break;
		}
		if (end != std::string::npos) {
			const std::string head = in.substr(0, end + 4);
			{
				std::lock_guard<std::mutex> lock(mu_);
				request_ = head;
			}
			if (respond_) answer(fd, head);
			else hold(fd);
		}
		close_socket(fd);
	}

	//何も返さず、相手が閉じるか止められるまで待つ
	void hold(socket_t fd) {
		std::string ignored;
		while (!stop_ && read_some(fd, ignored)) ignored.clear();
	}

	void answer(socket_t fd, const std::string& head_text) {
		RequestHead head;
		std::size_t consumed = 0;
		if (parse_request_head(head_text, kMaxTestBytes, head, consumed) != ParseResult::Ok) return;
		send_all(fd, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: "
			+ accept_key(head.headers.get("sec-websocket-key")) + "\r\n" + response_headers_ + "\r\n" + after_open_);

		FrameParser parser(true, kMaxTestBytes);
		std::string in;
		while (!stop_) {
			in.clear();
			if (!read_some(fd, in)) return;
			if (in.empty()) continue;
			std::vector<Frame> got;
			try {
				got = parser.push(in);
			} catch (const ProtocolError&) {
				return;	//クライアントが壊れたフレームを送った。記録せずに切り、テスト側の照合で失敗させる
			}
			bool closing = false;
			std::lock_guard<std::mutex> lock(mu_);
			for (Frame& f : got) {
				closing = closing || f.opcode == Opcode::Close;
				frames_.push_back(std::move(f));
			}
			if (closing) return;
		}
	}

	Listener listener_;
	std::string response_headers_;
	std::string after_open_;
	bool respond_;
	std::atomic<bool> stop_{false};
	mutable std::mutex mu_;
	std::string request_;
	std::vector<Frame> frames_;
	std::thread thread_;
};

//接続 1 回の結果
struct Outcome {
	bool opened = false;
	int close_code = 0;	//-1 は 5 秒待っても閉じなかった
	std::string error;
	std::vector<std::string> messages;
};

//options で繋ぎ、close まで待って結果を返す。close_on_open なら開いた直後に close(1000) する
Outcome connect_once(const std::string& url, const WebSocketClientOptions& options, bool close_on_open = true) {
	std::promise<Outcome> settled;	//ループの合流 (lt の破棄) より後に壊す
	auto seen = std::make_shared<Outcome>();	//ループスレッドだけが書き、settled で渡す
	LoopThread lt;
	std::shared_ptr<WebSocket> client;
	lt.loop().dispatch_sync([&] {
		client = connect_websocket(lt.loop(), url, options);
		std::weak_ptr<WebSocket> weak = client;
		client->on_open = [seen, weak, close_on_open] {
			seen->opened = true;
			if (!close_on_open) return;
			if (auto c = weak.lock()) c->close(1000);
		};
		client->on_message = [seen](std::string_view data, bool) { seen->messages.emplace_back(data); };
		client->on_error = [seen](const std::string& message) { seen->error = message; };
		client->on_close = [seen, &settled](int code, std::string_view) {
			seen->close_code = code;
			settled.set_value(*seen);
		};
	});
	auto f = settled.get_future();
	if (ready(f, 5000)) return f.get();

	//閉じなかった。settled を掴んだコールバックが後から呼ばれないよう、外してから返す
	lt.loop().dispatch_sync([&] {
		client->on_open = nullptr;
		client->on_message = nullptr;
		client->on_error = nullptr;
		client->on_close = nullptr;
	});
	Outcome stuck;
	stuck.close_code = -1;
	return stuck;
}

WebSocketClientOptions with_protocols(std::vector<std::string> protocols) {
	WebSocketClientOptions options;
	options.protocols = std::move(protocols);
	return options;
}

WebSocketClientOptions with_header(const std::string& name, const std::string& value) {
	WebSocketClientOptions options;
	options.headers = { { name, value } };
	return options;
}

bool rejected(EventLoop& loop, const std::string& url, const WebSocketClientOptions& options) {
	try {
		connect_websocket(loop, url, options);
	} catch (const std::invalid_argument&) {
		return true;
	}
	return false;
}

}

TEST(ws_client_cernere_subprotocol, "WebSocket クライアント: bearer とトークンを提示し、サーバが選んだ bearer で開いて ping に pong を返す (Cernere の project WS)") {
	HandshakeServer server("Sec-WebSocket-Protocol: bearer\r\n", encode_frame(Opcode::Text, kPing, false));
	WebSocketClientOptions options;
	options.protocols = { "bearer", kProjectToken };
	options.headers = { { "X-Request-Id", "req-1" } };

	std::promise<void> opened;
	std::promise<void> answered;
	LoopThread lt;
	std::shared_ptr<WebSocket> client;
	lt.loop().dispatch_sync([&] {
		client = connect_websocket(lt.loop(), server.url(), options);
		std::weak_ptr<WebSocket> weak = client;
		client->on_open = [&opened] { opened.set_value(); };
		//CernereProjectClient と同じく、ping には受け取った ts を付けた pong を返す
		client->on_message = [weak, &answered](std::string_view data, bool is_binary) {
			if (is_binary || data != kPing) return;
			if (auto c = weak.lock()) c->send(kPong);
			answered.set_value();
		};
	});

	auto opened_f = opened.get_future();
	CHECK(ready(opened_f));
	auto answered_f = answered.get_future();
	CHECK(ready(answered_f));
	CHECK(testing::wait_until([&] { return !server.frames().empty(); }));
	const std::vector<Frame> frames = server.frames();
	if (!frames.empty()) {
		CHECK(frames[0].opcode == Opcode::Text);
		CHECK_EQ(frames[0].payload, std::string(kPong));
	}

	const std::string request = server.request();
	CHECK(request.rfind("GET /ws/project HTTP/1.1\r\n", 0) == 0);
	CHECK(request.find("\r\nSec-WebSocket-Protocol: bearer, " + std::string(kProjectToken) + "\r\n") != std::string::npos);
	CHECK(request.find("\r\nX-Request-Id: req-1\r\n") != std::string::npos);
	CHECK(client->ready_state() == WebSocket::OPEN);
	client->terminate();
}

TEST(ws_client_default_request, "WebSocket クライアント: 設定なしの要求は従来どおりの見出しだけを送る") {
	HandshakeServer server("");
	const Outcome o = connect_once(server.url(), WebSocketClientOptions{});
	CHECK(o.opened);
	CHECK(o.error.empty());
	const std::string request = server.request();
	const std::string expected_prefix = "GET /ws/project HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(server.port())
		+ "\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ";
	CHECK(request.rfind(expected_prefix, 0) == 0);
	CHECK(request.find("Sec-WebSocket-Protocol") == std::string::npos);
	CHECK(request.size() >= 4 && request.compare(request.size() - 4, 4, "\r\n\r\n") == 0);
}

TEST(ws_client_no_subprotocol_selected, "WebSocket クライアント: 提示したのにサーバがサブプロトコルを返さない・空で返すときは、開かずに error と close(1006) (Node の WebSocket (undici) と同じ)") {
	for (const char* response_headers : { "", "Sec-WebSocket-Protocol: \r\n" }) {
		HandshakeServer server(response_headers);
		const Outcome o = connect_once(server.url(), with_protocols({ "bearer", "token-1" }));
		CHECK(!o.opened);
		CHECK_EQ(o.close_code, 1006);
		CHECK_EQ(o.error, "invalid Sec-WebSocket-Protocol");
		CHECK(server.request().find("\r\nSec-WebSocket-Protocol: bearer, token-1\r\n") != std::string::npos);
	}
}

TEST(ws_client_subprotocol_rejected, "WebSocket クライアント: 提示していない・複数・大小の違うサブプロトコルの選択は、開かずに error と close(1006)") {
	const auto check_rejected = [](const std::string& response_headers, const WebSocketClientOptions& options) {
		HandshakeServer server(response_headers);
		const Outcome o = connect_once(server.url(), options);
		CHECK(!o.opened);
		CHECK_EQ(o.close_code, 1006);
		CHECK_EQ(o.error, "invalid Sec-WebSocket-Protocol");
	};
	const WebSocketClientOptions offered = with_protocols({ "bearer", "token-1" });
	check_rejected("Sec-WebSocket-Protocol: other\r\n", offered);
	check_rejected("Sec-WebSocket-Protocol: Bearer\r\n", offered);	//大文字小文字も区別する
	check_rejected("Sec-WebSocket-Protocol: bearer, token-1\r\n", offered);	//1 つを選ばずに並べて返した
	check_rejected("Sec-WebSocket-Protocol: bearer\r\nSec-WebSocket-Protocol: bearer\r\n", offered);
	check_rejected("Sec-WebSocket-Protocol: bearer\r\n", WebSocketClientOptions{});	//何も提示していない
}

TEST(ws_client_invalid_options, "WebSocket クライアント: 不正なサブプロトコル・ヘッダ・期限と、上限を超える要求は接続前に std::invalid_argument") {
	LoopThread lt;
	EventLoop& loop = lt.loop();
	const std::string url = "ws://127.0.0.1:1/ws/project";

	CHECK(rejected(loop, url, with_protocols({ "" })));
	CHECK(rejected(loop, url, with_protocols({ "bearer token" })));
	CHECK(rejected(loop, url, with_protocols({ "bearer,token" })));
	CHECK(rejected(loop, url, with_protocols({ "bearer\r\nX-Injected: 1" })));
	CHECK(rejected(loop, url, with_protocols({ "\xE3\x81\x82" })));	//非 ASCII
	CHECK(rejected(loop, url, with_protocols({ "bearer", "token-1", "bearer" })));	//重複
	CHECK(rejected(loop, url, with_protocols({ "bearer", "Bearer" })));	//大文字小文字だけが違うものも重複 (Node の WebSocket と同じ)

	CHECK(rejected(loop, url, with_header("X-A", "a\r\nX-Injected: 1")));
	CHECK(rejected(loop, url, with_header("X-A", "a\nb")));
	CHECK(rejected(loop, url, with_header("X-A", "a\rb")));
	CHECK(rejected(loop, url, with_header("X A", "a")));
	CHECK(rejected(loop, url, with_header("", "a")));
	for (const char* name : { "Host", "connection", "UPGRADE", "Content-Length", "Transfer-Encoding", "Sec-WebSocket-Key",
			 "Sec-WebSocket-Version", "Sec-WebSocket-Protocol", "Sec-WebSocket-Extensions", "sec-websocket-accept" }) {
		CHECK(rejected(loop, url, with_header(name, "x")));
	}

	WebSocketClientOptions no_timeout;
	no_timeout.connect_timeout_ms = 0;
	CHECK(rejected(loop, url, no_timeout));
	no_timeout.connect_timeout_ms = -1;
	CHECK(rejected(loop, url, no_timeout));

	//受信の上限 0 は不可。connect_websocket(loop, url, {}) は max_payload 版 (0) に解決されるので、黙って壊れた接続にならず投げる
	WebSocketClientOptions no_payload;
	no_payload.max_payload = 0;
	CHECK(rejected(loop, url, no_payload));
	const auto rejected_call = [](const std::function<void()>& call) {
		try {
			call();
		} catch (const std::invalid_argument&) {
			return true;
		}
		return false;
	};
	CHECK(rejected_call([&] { connect_websocket(loop, url, {}); }));
	CHECK(rejected_call([&] { connect_websocket(loop, url, std::size_t{ 0 }); }));

	//要求のヘッダ部は kMaxClientHandshakeBytes まで (Node・Portus のサーバもヘッダ部 16KiB 超は受けない)
	CHECK(rejected(loop, url, with_protocols({ std::string(kMaxClientHandshakeBytes, 'a') })));
	CHECK(rejected(loop, url, with_header("X-Large", std::string(kMaxClientHandshakeBytes, 'a'))));

	//wss:// は設定付きでも持たない
	CHECK(rejected(loop, "wss://127.0.0.1:1/ws/project", WebSocketClientOptions{}));
}

TEST(ws_client_large_header_within_limit, "WebSocket クライアント: 上限の内側の追加ヘッダはそのまま送る") {
	HandshakeServer server("");
	const std::string value(1024, 'a');
	const Outcome o = connect_once(server.url(), with_header("X-Fits", value));
	CHECK(o.opened);
	CHECK(server.request().find("\r\nX-Fits: " + value + "\r\n") != std::string::npos);
}

TEST(ws_client_connect_timeout, "WebSocket クライアント: connect_timeout_ms までに 101 が来なければ error と close(1006)") {
	HandshakeServer server("", "", false);
	WebSocketClientOptions options;
	options.connect_timeout_ms = 200;
	const auto started = std::chrono::steady_clock::now();
	const Outcome o = connect_once(server.url(), options);
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
	CHECK(!o.opened);
	CHECK_EQ(o.close_code, 1006);
	CHECK_EQ(o.error, "connect timeout");
	CHECK(ms >= 150 && ms < 2000);
}

//テストのサーバは 101 と後続のフレームを 1 回で送るので、クライアントはたいてい 1 回の読み込みで両方を受け取る。
//  同じ読み込みの後ろに上限超過・不正なフレームがあっても、前の完全なメッセージを先に on_message へ渡すこと (Node の ws と同じ)
TEST(ws_client_max_payload, "WebSocket クライアント: max_payload までは受け、超えたメッセージは 1009 で切断する") {
	const std::string frames = encode_frame(Opcode::Text, std::string(16, 'a'), false) + encode_frame(Opcode::Text, std::string(17, 'b'), false);
	HandshakeServer server("", frames);
	WebSocketClientOptions options;
	options.max_payload = 16;
	const Outcome o = connect_once(server.url(), options, false);
	CHECK(o.opened);
	CHECK_EQ(o.close_code, 1009);
	CHECK_EQ(o.messages.size(), 1u);
	if (!o.messages.empty()) CHECK_EQ(o.messages[0], std::string(16, 'a'));

	//クライアントは 1009 の close フレームを送ってから閉じる
	CHECK(testing::wait_until([&] { return !server.frames().empty(); }));
	const std::vector<Frame> got = server.frames();
	if (!got.empty()) {
		CHECK(got.back().opcode == Opcode::Close);
		CHECK_EQ(got.back().payload, std::string("\x03\xF1", 2));
	}
}

TEST(ws_client_message_before_protocol_error, "WebSocket クライアント: 同じ読み込みの後ろに不正なフレームがあっても、前のメッセージを届けてから 1002 で切断する") {
	std::string invalid = encode_frame(Opcode::Text, "x", false);
	invalid[0] = static_cast<char>(invalid[0] | 0x40);	//RSV1 (拡張を取り決めていないので不正)
	HandshakeServer server("", encode_frame(Opcode::Text, kPing, false) + invalid);
	const Outcome o = connect_once(server.url(), WebSocketClientOptions{}, false);
	CHECK(o.opened);
	CHECK_EQ(o.close_code, 1002);
	CHECK_EQ(o.messages.size(), 1u);
	if (!o.messages.empty()) CHECK_EQ(o.messages[0], std::string(kPing));
}
