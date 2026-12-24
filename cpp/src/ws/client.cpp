// Domain: realtime-socket
#include "portus/ws.hpp"

#include <stdexcept>

#include "../core/tls_client.hpp"
#include "client_handshake.hpp"
#include "portus/tcp_conn.hpp"
#include "portus/url.hpp"

namespace portus {

namespace {

//接続 → ハンドシェイクまでを進める。候補のアドレスを順に試す
struct Connector : std::enable_shared_from_this<Connector> {
	EventLoop& loop;
	std::shared_ptr<WebSocket> ws;
	Url url;
	ClientHandshake handshake;
	int connect_timeout_ms;
	std::string ca_file;
	std::shared_ptr<ssl_ctx_st> tls;	//wss のときだけ
	std::vector<SockAddr> addrs;
	std::size_t index = 0;
	socket_t fd = kInvalidSocket;
	std::shared_ptr<TcpConn> tcp;
	std::string in;
	std::uint64_t timer = 0;
	bool done = false;

	Connector(EventLoop& loop_, std::shared_ptr<WebSocket> ws_, Url url_, ClientHandshake handshake_, const WebSocketClientOptions& options)
		: loop(loop_), ws(std::move(ws_)), url(std::move(url_)), handshake(std::move(handshake_)), connect_timeout_ms(options.connect_timeout_ms), ca_file(options.ca_file) {}

	void start() {
		try {
			if (url.scheme == "wss") tls = tls_client_context(ca_file);
			addrs = resolve_tcp(url.host, url.port);
		} catch (const std::exception& ex) {
			return fail(ex.what());
		}
		std::shared_ptr<Connector> self = shared_from_this();
		timer = loop.set_timer(connect_timeout_ms, [self] {
			self->timer = 0;
			self->fail("connect timeout");
		});
		try_next();
	}

	void try_next() {
		std::shared_ptr<Connector> self = shared_from_this();
		while (index < addrs.size()) {
			bool in_progress = false;
			fd = start_connect(addrs[index++], &in_progress);
			if (fd == kInvalidSocket) continue;
			if (!in_progress) return connected();

			loop.add(fd, kWrite, [self](unsigned) {
				const socket_t s = self->fd;
				self->loop.remove(s);
				if (self->done) return close_socket(s);
				if (socket_error(s) == 0) return self->connected();
				close_socket(s);
				self->fd = kInvalidSocket;
				self->try_next();
			});
			return;
		}
		fail("cannot connect to " + url.host_header());
	}

	void connected() {
		std::shared_ptr<Connector> self = shared_from_this();
		tcp = std::make_shared<TcpConn>(loop, fd, kDefaultMaxBuffered);
		fd = kInvalidSocket;
		tcp->set_on_data([self](const char* data, std::size_t len) { self->on_data(data, len); });
		tcp->set_on_close([self] {
			const std::string reason = self->tcp ? self->tcp->tls_failure() : std::string();
			self->fail(reason.empty() ? "connection closed during handshake" : reason);
		});
		if (tls) {
			try {
				tcp->enable_tls_client(tls, url.host);
			} catch (const std::exception& ex) {
				return fail(ex.what());
			}
		}
		tcp->start();
		tcp->write(handshake.request);
	}

	void on_data(const char* data, std::size_t len) {
		if (done) return;
		in.append(data, len);

		ResponseHead head;
		std::size_t consumed = 0;
		const ParseResult r = parse_response_head(in, kMaxClientHandshakeBytes, head, consumed);
		if (r == ParseResult::Incomplete) return;
		if (r == ParseResult::Bad) return fail("invalid handshake response");
		if (const auto problem = check_server_handshake(head, handshake)) return fail(*problem);

		done = true;
		if (timer) loop.cancel_timer(timer);
		timer = 0;
		const std::string rest = in.substr(consumed);
		std::shared_ptr<WebSocket> socket = ws;
		std::shared_ptr<TcpConn> conn = std::move(tcp);
		ws.reset();

		socket->attach(conn);	//ここで conn のコールバックが WebSocket のものに替わる
		if (socket->ready_state() != WebSocket::OPEN) return;
		if (auto cb = socket->on_open) cb();	//差し替えられても壊れないよう写してから呼ぶ
		socket->receive(rest);
	}

	void fail(const std::string& message) {
		if (done) return;
		done = true;
		if (timer) loop.cancel_timer(timer);
		timer = 0;
		if (fd != kInvalidSocket) {
			loop.remove(fd);
			close_socket(fd);
			fd = kInvalidSocket;
		}
		std::shared_ptr<TcpConn> conn = std::move(tcp);
		if (conn) conn->close();
		std::shared_ptr<WebSocket> socket = std::move(ws);
		if (socket) socket->fail_connect(message);
	}
};

}

std::shared_ptr<WebSocket> connect_websocket(EventLoop& loop, const std::string& url_text, const WebSocketClientOptions& options) {
	Url url;
	if (!parse_url(url_text, url)) throw std::invalid_argument("invalid url");
	if (url.scheme != "ws" && url.scheme != "wss") throw std::invalid_argument("unsupported protocol " + url.scheme);
	if (options.connect_timeout_ms <= 0) throw std::invalid_argument("connect_timeout_ms must be positive");
	//0 では空でないメッセージがすべて 1009 になる。connect_websocket(loop, url, {}) が max_payload 版に解決されて 0 になる誤りもここで止める
	if (options.max_payload == 0) throw std::invalid_argument("max_payload must be positive");
	ClientHandshake handshake = prepare_client_handshake(url, options);	//不正な設定はここで投げる (まだ何も始めていない)

	auto ws = std::make_shared<WebSocket>(loop, true, options.max_payload);
	auto connector = std::make_shared<Connector>(loop, ws, std::move(url), std::move(handshake), options);
	//必ず後で始める。呼び出し側が戻り値へコールバックを設定する間に事象が起きないようにする
	loop.post([connector] { connector->start(); });
	return ws;
}

std::shared_ptr<WebSocket> connect_websocket(EventLoop& loop, const std::string& url_text, std::size_t max_payload) {
	WebSocketClientOptions options;
	options.max_payload = max_payload;
	return connect_websocket(loop, url_text, options);
}

}
