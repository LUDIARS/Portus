// Domain: http-server
#include "portus/http.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

#include "portus/id.hpp"
#include "portus/tcp_conn.hpp"
#include "portus/thread_pool.hpp"
#include "portus/util.hpp"
#include "body_limit.hpp"
#include "cors.hpp"
#include "fixed_reply.hpp"
#include "websocket_upgrade.hpp"

namespace portus {

namespace {

using Clock = std::chrono::steady_clock;

const std::size_t kNoBufferLimit = static_cast<std::size_t>(-1);	//応答は 1 接続 1 つずつで、大きさはハンドラが決める
const int kLingerMs = 2000;
const int kAcceptRetryMs = 100;
//drain の終わりに WebSocket が閉じ切ったかを見る間隔。WebSocket が閉じても HttpServer には知らせが来ないため見回る
const int kDrainPollMs = 50;

//Writing: 応答を送り切るまで読み止めて待つ (読まずに要求だけ送り続ける相手に応答を溜め込まない)
enum class State { Head, Body, Handling, Writing, Closing };

//ヘッダ部を読んだ後の進み方
enum class HeadOutcome {
	ReadBody,	//本文を受ける (ハンドラへ渡す、または読み捨ててから決まった応答を返す)
	Next,		//応答済みで、同じ接続の次の要求へ進める
	Stop,		//応答待ち、または接続を閉じる
};

struct Conn {
	std::uint64_t id = 0;
	std::shared_ptr<TcpConn> tcp;
	std::string remote;
	std::string local;
	std::string in;
	State state = State::Head;
	RequestHead head;
	std::string req_id;
	std::uint64_t content_length = 0;	//ヘッダ部の Content-Length
	std::size_t body_len = 0;			//受ける (読み捨てる) 本文の残り
	bool keep_alive = true;
	bool receiving = false;	//要求の最初のバイトが届いたか
	Clock::time_point deadline;
	Clock::time_point started;
	std::uint64_t sent_mark = 0;		//送信待ちがある間、最後に送信が進んだ時点の送信量と時刻
	Clock::time_point sent_at;
	//接続が閉じたら立てる。ハンドラの RequestContext::disconnected と同じもの
	std::shared_ptr<std::atomic<bool>> disconnected = std::make_shared<std::atomic<bool>>(false);
	std::shared_ptr<RequestContext> ctx;	//ヘッダ部の段階で一致したルートの文脈。本文を受け切ったらハンドラへ渡す
	std::optional<Reply> reply_after_body;	//本文を読み捨ててから返す応答 (未一致・preflight)
	bool drop_body = false;	//ハンドラへ本文を渡さないメソッド (GET など)。溜めずに読み捨ててからハンドラへ進む
};

bool has_body_method(const std::string& method) {
	return method == "POST" || method == "PUT" || method == "PATCH" || method == "DELETE";
}

//Host ヘッダからポートを除いた名前 (小文字)
std::string host_name(std::string_view host) {
	if (!host.empty() && host[0] == '[') {
		const std::size_t end = host.find(']');
		return to_lower(host.substr(0, end == std::string_view::npos ? host.size() : end + 1));
	}
	return to_lower(host.substr(0, host.find(':')));
}

//相手が付けた要求の ID として使える値か。ログの 1 行と応答のヘッダにそのまま入る
bool is_request_id(std::string_view value) {
	return !value.empty() && value.size() <= 200 && value.find_first_not_of(
		"!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~") == std::string_view::npos;
}

std::string path_of(const std::string& target) {
	return target.substr(0, target.find('?'));
}

//応答を 1 つのバイト列にする。ハンドラが入れたヘッダに改行などがあれば例外
std::string serialize(const Reply& reply, const std::string& req_id, bool keep_alive, bool head_only) {
	const bool no_body = reply.status == 204 || reply.status == 304;
	std::string out = "HTTP/1.1 " + std::to_string(reply.status) + " " + status_text(reply.status) + "\r\n";
	for (const auto& kv : reply.headers) {
		const std::string name = to_lower(kv.first);
		if (!is_valid_header_name(name) || !is_valid_header_value(kv.second)) throw std::runtime_error("invalid response header " + name);
		if (name == "content-length" || name == "connection" || name == "transfer-encoding" || name == "x-request-id") continue;
		out += name + ": " + kv.second + "\r\n";
	}
	if (!req_id.empty()) out += "x-request-id: " + req_id + "\r\n";
	if (!no_body) out += "content-length: " + std::to_string(reply.body.size()) + "\r\n";
	out += keep_alive ? "connection: keep-alive\r\n\r\n" : "connection: close\r\n\r\n";
	if (!no_body && !head_only) out += reply.body;
	return out;
}

//残りの本文を溜めずに読み捨てる。読み終えたら true
bool discard_body(Conn& conn) {
	const std::size_t take = std::min(conn.in.size(), conn.body_len);
	conn.in.erase(0, take);
	conn.body_len -= take;
	return conn.body_len == 0;
}

}

struct HttpServer::Impl : std::enable_shared_from_this<HttpServer::Impl> {
	EventLoop& loop;
	HttpServerOptions options;
	Logger log;

	mutable std::mutex router_mu;
	std::shared_ptr<const Router> router;

	std::unique_ptr<ThreadPool> pool;
	socket_t listener = kInvalidSocket;
	std::unordered_map<std::uint64_t, std::shared_ptr<Conn>> conns;
	detail::UpgradedWebSockets upgraded;
	std::uint64_t next_id = 1;
	std::uint64_t sweep_timer = 0;
	std::uint64_t accept_timer = 0;
	std::atomic<bool> closed{false};

	//正常停止 (drain) の状態。ループスレッドだけが触る
	bool draining = false;
	bool drain_done = false;
	bool in_shutdown = false;
	std::uint64_t drain_timer = 0;
	std::uint64_t drain_poll_timer = 0;
	std::vector<std::function<void()>> drain_callbacks;

	Impl(EventLoop& loop_, HttpServerOptions options_) : loop(loop_), options(std::move(options_)), log(options.log) {
		if (options.websocket_upgrade && !detail::valid_websocket_upgrade_options(*options.websocket_upgrade)) {
			throw std::invalid_argument("invalid WebSocket upgrade options");
		}
		if (options.cors) detail::validate_cors_options(*options.cors);
		detail::validate_body_limits(options, options.routes);
		router = std::make_shared<const Router>(std::move(options.routes), options.routing);
		options.routes.clear();
		if (options.worker_threads > 0) pool = std::make_unique<ThreadPool>(options.worker_threads, options.max_pending);
	}

	std::shared_ptr<const Router> current_router() const {
		std::lock_guard<std::mutex> lock(router_mu);
		return router;
	}

	//--- 接続の受け入れ ---

	void watch_listener() {
		std::shared_ptr<Impl> self = shared_from_this();
		loop.add(listener, kRead, [self](unsigned) { self->on_accept(); });
	}

	//accept が待ち以外で失敗した (fd の上限など)。待ち受けたままだと poll がすぐ戻り続けるので、少し外してから戻す
	void back_off_accept() {
		loop.remove(listener);
		std::weak_ptr<Impl> weak = shared_from_this();
		accept_timer = loop.set_timer(kAcceptRetryMs, [weak] {
			auto self = weak.lock();
			if (!self) return;
			self->accept_timer = 0;
			if (self->listener != kInvalidSocket) self->watch_listener();
		});
	}

	void on_accept() {
		for (;;) {
			std::string peer;
			const socket_t fd = accept_tcp(listener, &peer);
			if (fd == kInvalidSocket) {
				if (!last_error_would_block()) back_off_accept();
				return;
			}
			if (conns.size() + upgraded.live_count() >= options.max_connections) {
				close_socket(fd);
				continue;
			}

			auto conn = std::make_shared<Conn>();
			conn->id = next_id++;
			conn->remote = peer;
			conn->local = local_address(fd);
			conn->deadline = Clock::now() + std::chrono::milliseconds(options.request_timeout_ms);
			conn->tcp = std::make_shared<TcpConn>(loop, fd, kNoBufferLimit);
			if (options.tls) {
				try {
					conn->tcp->enable_tls(options.tls);
				} catch (const std::exception& ex) {
					log.warn("tls session failed", Json::object({ { "error", Json(ex.what()) } }));
					continue;	//conn と一緒に TcpConn が fd を閉じる
				}
			}

			std::weak_ptr<Impl> weak = shared_from_this();
			const std::uint64_t id = conn->id;
			conn->tcp->set_on_data([weak, id](const char* data, std::size_t len) {
				if (auto self = weak.lock()) self->on_data(id, data, len);
			});
			conn->tcp->set_on_close([weak, id, flag = conn->disconnected] {
				flag->store(true);
				auto self = weak.lock();
				if (!self) return;
				self->conns.erase(id);
				self->check_drained();
			});
			conn->tcp->set_on_drain([weak, id] {
				if (auto self = weak.lock()) self->on_drain(id);
			});
			conns[id] = conn;
			conn->tcp->start();
		}
	}

	std::shared_ptr<Conn> find(std::uint64_t id) {
		auto it = conns.find(id);
		return it == conns.end() ? nullptr : it->second;
	}

	//--- 要求の読み取り ---

	void on_data(std::uint64_t id, const char* data, std::size_t len) {
		std::shared_ptr<Conn> conn = find(id);
		if (!conn || conn->state == State::Writing || conn->state == State::Closing) return;
		if (conn->state == State::Handling) {
			//watch_client_close で相手の切断を見るために読み続けている間に届いた続きの要求。取っておき、応答まで読み止める
			conn->in.append(data, len);
			conn->tcp->pause_read(true);
			return;
		}

		if (!conn->receiving) {
			conn->receiving = true;
			conn->deadline = Clock::now() + std::chrono::milliseconds(options.request_timeout_ms);
		}
		conn->in.append(data, len);
		process(conn);
	}

	//溜まっている入力から要求を取り出して処理する。同じ接続で続けて届いた分も、スタックを深くせずに順に進める
	void process(const std::shared_ptr<Conn>& conn) {
		for (;;) {
			if (conn->tcp->closed()) return;

			if (conn->state == State::Head) {
				if (conn->in.empty()) return;
				conn->receiving = true;

				std::size_t consumed = 0;
				conn->head = RequestHead();
				const ParseResult r = parse_request_head(conn->in, options.max_header_bytes, conn->head, consumed);
				if (r == ParseResult::Incomplete) return;

				conn->started = Clock::now();
				conn->req_id = uuidv4();
				if (r == ParseResult::Bad) {
					const std::size_t end = conn->in.find("\r\n\r\n");
					const bool too_large = end == std::string::npos || end + 4 > options.max_header_bytes;
					conn->head = RequestHead();
					reject(conn, too_large ? 431 : 400, too_large ? "header too large." : "bad request.");
					return;
				}
				conn->in.erase(0, consumed);
				if (options.accept_request_id) {
					const std::string given = conn->head.headers.get("x-request-id");
					if (is_request_id(given)) conn->req_id = given;
				}
				if (!accept_head(conn)) return;
				const HeadOutcome outcome = route_head(conn);
				if (outcome == HeadOutcome::Stop) return;
				if (outcome == HeadOutcome::Next) continue;
				if (conn->body_len > 0 && header_has_token(conn->head.headers.get("expect"), "100-continue")) {
					conn->tcp->write("HTTP/1.1 100 Continue\r\n\r\n");
					if (conn->tcp->closed()) return;
				}
				conn->state = State::Body;
			}

			if (conn->state != State::Body) return;
			if (conn->reply_after_body) {
				if (!discard_body(*conn)) return;
				Reply reply = std::move(*conn->reply_after_body);
				conn->reply_after_body.reset();
				if (!respond(conn, std::move(reply), "-")) return;
				continue;
			}
			if (conn->drop_body) {
				if (!discard_body(*conn)) return;
				conn->drop_body = false;
				if (!dispatch(conn, std::string())) return;
				continue;
			}
			if (conn->in.size() < conn->body_len) return;
			std::string body = conn->in.substr(0, conn->body_len);
			conn->in.erase(0, conn->body_len);
			if (!dispatch(conn, std::move(body))) return;	//応答待ち、または接続を閉じる
		}
	}

	//ヘッダを見て受けるかどうか決める。受けないときは応答を返して false
	bool accept_head(const std::shared_ptr<Conn>& conn) {
		const Headers& h = conn->head.headers;
		conn->keep_alive = conn->head.minor_version == 1
			? !header_has_token(h.get("connection"), "close")
			: header_has_token(h.get("connection"), "keep-alive");

		//chunked は受けない。長さの解釈が前段のプロキシと食い違うと、要求を紛れ込まされる
		if (h.find("transfer-encoding")) {
			reject(conn, 411, "length required.");
			return false;
		}
		conn->content_length = 0;
		if (!parse_content_length(h, conn->content_length)) {
			reject(conn, 400, "bad request.");
			return false;
		}
		if (!options.allowed_hosts.empty()) {
			const std::string host = host_name(h.get("host"));
			bool allowed = false;
			for (const std::string& a : options.allowed_hosts) allowed = allowed || to_lower(a) == host;
			if (!allowed) {
				reject(conn, 421, "misdirected request.");
				return false;
			}
		}
		conn->body_len = 0;
		conn->drop_body = false;
		return true;
	}

	//ルートを引き、本文を読む前に決まること (WebSocket・preflight・未一致・受付判定・本文上限) を片付ける
	HeadOutcome route_head(const std::shared_ptr<Conn>& conn) {
		const std::shared_ptr<const Router> table = current_router();
		std::optional<RouteMatch> match = table->match(conn->head.method, conn->head.target);
		const RouteDef* route = match ? match->def.get() : nullptr;

		//WebSocket の切り替え要求と表に無い要求は受付判定を通らない。本文長を先に見る (shared-http-websocket.md の順)
		const bool websocket = options.websocket_upgrade && detail::is_websocket_upgrade_target(conn->head, options.websocket_upgrade->path);
		if (websocket || !match) {
			if (exceeds_body_limit(*conn, route)) return reply_body_too_large(conn, route);
			conn->body_len = static_cast<std::size_t>(conn->content_length);
			if (websocket && try_websocket_upgrade(conn, *options.websocket_upgrade)) return HeadOutcome::Stop;
		}
		if (!match) {
			//表に無いものは別のルートへ回さない。応答だけを決めておき、本文を読み捨ててから返す (接続は続けられる)
			conn->reply_after_body = unmatched_reply(*table, conn->head);
			return HeadOutcome::ReadBody;
		}
		return route_matched(conn, std::move(*match));
	}

	//表に一致した要求。受付判定 (認証・流量制限) を本文上限より先に行う (Node の requireAuth → レート制限 → bodyLimit の順)
	//  どちらも本文を 1 バイトも溜めないうちに決まるので、順を入れ替えても受ける量は増えない
	HeadOutcome route_matched(const std::shared_ptr<Conn>& conn, RouteMatch match) {
		std::shared_ptr<RequestContext> ctx = make_context(*conn, std::move(match));
		if (options.admit) {
			std::optional<Reply> refused = run_admit(*ctx, conn->head);
			if (conn->tcp->closed()) return HeadOutcome::Stop;
			if (refused) return reply_before_body(conn, std::move(*refused), ctx->route->handler_name());
		}
		if (exceeds_body_limit(*conn, ctx->route.get())) return reply_body_too_large(conn, ctx->route.get());
		conn->body_len = static_cast<std::size_t>(conn->content_length);
		conn->drop_body = !has_body_method(ctx->method);
		conn->ctx = std::move(ctx);
		return HeadOutcome::ReadBody;
	}

	//Content-Length だけで判定する。本文は 1 バイトも溜めていない
	bool exceeds_body_limit(const Conn& conn, const RouteDef* route) const {
		return conn.content_length > detail::body_limit_for(options, route);
	}

	//本文上限を超えた要求への 413。ルートの差し替えが優先
	HeadOutcome reply_body_too_large(const std::shared_ptr<Conn>& conn, const RouteDef* route) {
		const HeadReplyBuilder& build = route && route->body_too_large ? route->body_too_large : options.body_too_large;
		Reply reply = detail::build_fixed_reply(build, conn->head, detail::default_body_too_large(), log, "body_too_large");
		return reply_before_body(conn, std::move(reply), route ? route->handler_name() : "-");
	}

	//表に一致しない要求への応答。CORS を受けるときは、表にあるパスへの OPTIONS に preflight で答える
	Reply unmatched_reply(const Router& table, const RequestHead& head) const {
		if (options.cors && head.method == "OPTIONS" && table.has_path(head.target)) return detail::cors_preflight(*options.cors, head.headers);
		return detail::build_fixed_reply(options.not_found, head, detail::default_not_found(), log, "not_found");
	}

	//本文を読む前に返す。本文が届く途中なら読まずに接続を閉じる (本文の続きを次の要求と取り違えない)
	HeadOutcome reply_before_body(const std::shared_ptr<Conn>& conn, Reply reply, const std::string& handler) {
		if (conn->content_length > 0) conn->keep_alive = false;
		return respond(conn, std::move(reply), handler) ? HeadOutcome::Next : HeadOutcome::Stop;
	}

	std::shared_ptr<RequestContext> make_context(const Conn& conn, RouteMatch match) const {
		auto ctx = std::make_shared<RequestContext>();
		ctx->req_id = conn.req_id;
		ctx->method = conn.head.method;
		ctx->path = path_of(conn.head.target);
		ctx->target = conn.head.target;
		ctx->remote_addr = conn.remote;
		ctx->local_addr = conn.local;
		ctx->headers = conn.head.headers;
		ctx->route = std::move(match.def);
		ctx->params = std::move(match.params);
		ctx->query = std::move(match.query);
		ctx->raw_query = std::move(match.raw_query);
		ctx->log = log.child("req", Json::object({ { "reqId", Json(ctx->req_id) } }));
		ctx->disconnected = conn.disconnected;
		return ctx;
	}

	//受付判定を呼ぶ。例外は内部エラーの応答にする
	std::optional<Reply> run_admit(RequestContext& ctx, const RequestHead& head) const {
		try {
			return options.admit(ctx);
		} catch (const std::exception& ex) {
			log_failure(ctx, "admit failed", ctx.route->handler_name(), ex.what());
		} catch (...) {
			log_failure(ctx, "admit failed", ctx.route->handler_name(), "unknown exception");
		}
		return detail::build_fixed_reply(options.internal_error, head, detail::default_internal_error(), log, "internal_error");
	}

	bool try_websocket_upgrade(const std::shared_ptr<Conn>& conn, const WebSocketUpgradeOptions& ws) {
		const auto disposition = detail::inspect_websocket_upgrade(conn->head, ws.path, conn->body_len);
		if (disposition == detail::UpgradeDisposition::Http) return false;
		if (disposition == detail::UpgradeDisposition::BadRequest) {
			reject(conn, 400, "invalid websocket upgrade.");
			return true;
		}
		if (draining) {
			//停止中は新しい WebSocket を受けない。1001 を送った後に増えると、drain がそれを待って期限まで終わらない
			reject(conn, 503, "server shutting down.");
			return true;
		}

		std::optional<Json> authorization;
		try {
			authorization = ws.authorize(conn->head, conn->remote);
		} catch (...) {
			if (!conn->tcp->closed()) reject(conn, 500, "internal error.");
			return true;
		}
		if (conn->tcp->closed()) return true;
		if (!authorization) {
			reject(conn, 403, "forbidden.");
			return true;
		}

		//HTTP の接続表と TCP への参照を手放してから、同じソケットの購読を WebSocket に渡す。
		auto tcp = std::move(conn->tcp);
		conns.erase(conn->id);
		try {
			upgraded.adopt(loop, ws, tcp, conn->head, *authorization, conn->in);
		} catch (...) {
			tcp->close();
		}
		check_drained();
		return true;
	}

	//--- ハンドラの実行 ---

	Reply call_handler(RequestContext& ctx) const {
		const RouteDef& def = *ctx.route;
		if (def.handler) return def.handler(ctx);
		const auto it = options.handlers.find(def.handler_ref);
		if (it == options.handlers.end() || !it->second) return text("handler not found.", 404);
		return it->second(ctx);
	}

	//ミドルウェアを外側から順に重ね、最後にハンドラを呼ぶ
	Reply run_pipeline(RequestContext& ctx, std::size_t index) const {
		if (index >= options.middlewares.size()) return call_handler(ctx);
		bool called = false;
		return options.middlewares[index](ctx, [&]() -> Reply {
			if (called) throw std::logic_error("next() called multiple times");
			called = true;
			return run_pipeline(ctx, index + 1);
		});
	}

	//例外を内部エラーの応答に変えてパイプラインを実行する
	Reply run_guarded(RequestContext& ctx, const std::string& handler) const {
		try {
			return run_pipeline(ctx, 0);
		} catch (const std::exception& ex) {
			log_failure(ctx, "handler failed", handler, ex.what());
		} catch (...) {
			log_failure(ctx, "handler failed", handler, "unknown exception");
		}
		RequestHead head;
		head.method = ctx.method;
		head.target = ctx.target;
		head.headers = ctx.headers;
		return detail::build_fixed_reply(options.internal_error, head, detail::default_internal_error(), log, "internal_error");
	}

	//戻り値: 応答まで済んで、同じ接続の次の要求へ進めるか
	bool dispatch(const std::shared_ptr<Conn>& conn, std::string body) {
		conn->state = State::Handling;
		//相手の切断を見るときは読み続ける。先読み済みの要求があれば、それ以上は溜めないように読み止める
		if (!options.watch_client_close || !conn->in.empty()) conn->tcp->pause_read(true);

		std::shared_ptr<RequestContext> ctx = std::move(conn->ctx);
		if (has_body_method(ctx->method)) ctx->body = std::move(body);

		const std::string handler = ctx->route->handler_name();
		//ワーカー無し: ループスレッドでそのまま実行する (ハンドラがブロックしない前提の構成)
		if (!pool) {
			merge_request_body(*ctx);
			return respond(conn, run_guarded(*ctx, handler), handler);
		}

		std::shared_ptr<Impl> self = shared_from_this();
		const std::uint64_t id = conn->id;
		const bool queued = pool->submit([self, ctx, id, handler] {
			//ボディの解析は大きいと重いので、ループではなくワーカーで行う
			self->merge_request_body(*ctx);
			auto reply = std::make_shared<Reply>(self->run_guarded(*ctx, handler));
			//ハンドラの中で close されていたら、ループはもう使えないかもしれない (応答を受ける接続も残っていない)
			if (self->closed.load()) return;
			self->loop.post([self, id, reply, handler] {
				std::shared_ptr<Conn> c = self->find(id);
				if (c && self->respond(c, std::move(*reply), handler)) self->process(c);
			});
		});
		if (!queued) return respond(conn, detail::build_fixed_reply(options.server_busy, conn->head, detail::default_server_busy(), log, "server_busy"), handler);
		return false;
	}

	static void merge_request_body(RequestContext& ctx) {
		if (!ctx.body.empty() && ctx.route->should_merge_body) merge_body(ctx.query, ctx.body, ctx.params);
	}

	void log_failure(const RequestContext& ctx, std::string_view msg, const std::string& handler, const std::string& what) const {
		log.error(msg, Json::object({
			{ "reqId", Json(ctx.req_id) }, { "method", Json(ctx.method) }, { "path", Json(ctx.path) }, { "handler", Json(handler) }, { "err", Json(what) },
		}));
	}

	//--- 応答 ---

	void with_cors(Reply& reply) const {
		if (options.cors) detail::add_cors_headers(*options.cors, reply.headers);
	}

	//応答をバイト列にする。ヘッダが不正なら内部エラーの応答に、それも不正なら既定の 500 に差し替える (reply も差し替える)
	std::string encode(const Conn& conn, Reply& reply, bool keep, bool head_only, const std::string& handler) const {
		with_cors(reply);
		try {
			return serialize(reply, conn.req_id, keep, head_only);
		} catch (const std::exception& ex) {
			log.error("handler failed", Json::object({ { "reqId", Json(conn.req_id) }, { "handler", Json(handler) }, { "err", Json(ex.what()) } }));
		}
		reply = detail::build_fixed_reply(options.internal_error, conn.head, detail::default_internal_error(), log, "internal_error");
		with_cors(reply);
		try {
			return serialize(reply, conn.req_id, keep, head_only);
		} catch (const std::exception& ex) {
			log.error("reply builder failed", Json::object({ { "hook", Json("internal_error") }, { "err", Json(ex.what()) } }));
		}
		reply = detail::default_internal_error();
		with_cors(reply);
		return serialize(reply, conn.req_id, keep, head_only);
	}

	//戻り値: 接続を続け、次の要求を待つ状態に戻したか
	bool respond(const std::shared_ptr<Conn>& conn, Reply reply, const std::string& handler) {
		const bool keep = conn->keep_alive && !closed && !draining;
		const bool head_only = conn->head.method == "HEAD";
		const std::string bytes = encode(*conn, reply, keep, head_only, handler);
		access_log(*conn, handler, reply.status);
		conn->tcp->write(bytes);
		if (conn->tcp->closed()) return false;

		if (!keep) {
			linger(conn);
			return false;
		}
		if (conn->tcp->buffered() > 0) {
			//送り切るまで次の要求は読まない。続きは on_drain から
			conn->state = State::Writing;
			conn->tcp->pause_read(true);
			mark_sent(*conn);
			return false;
		}
		wait_next(conn);
		return true;
	}

	//応答を送り切った。keep-alive の待ち時間はここから数える
	void wait_next(const std::shared_ptr<Conn>& conn) {
		conn->state = State::Head;
		conn->receiving = false;
		conn->deadline = Clock::now() + std::chrono::milliseconds(options.keep_alive_timeout_ms);
		conn->tcp->pause_read(false);
	}

	void on_drain(std::uint64_t id) {
		std::shared_ptr<Conn> conn = find(id);
		if (!conn) return;
		if (conn->state == State::Closing) {
			conn->deadline = Clock::now() + std::chrono::milliseconds(kLingerMs);
			return;
		}
		if (conn->state != State::Writing) return;
		if (draining) {
			//停止中は次の要求を待たない。送り切った応答が相手に届くよう、閉じる前に少し待つ
			linger(conn);
			return;
		}
		wait_next(conn);
		process(conn);	//送り切るのを待つ間に届いていた (先読み済みの) 要求を進める
	}

	static void mark_sent(Conn& conn) {
		conn.sent_mark = conn.tcp->sent_bytes();
		conn.sent_at = Clock::now();
	}

	//要求を最後まで読まずに返す応答 (400 / 411 / 421 / 431 など)。接続は続けない
	void reject(const std::shared_ptr<Conn>& conn, int status, const char* message) {
		conn->keep_alive = false;
		Reply reply = text(message, status);
		with_cors(reply);
		std::string bytes = serialize(reply, conn->req_id, false, conn->head.method == "HEAD");
		access_log(*conn, "-", status);
		conn->tcp->write(bytes);
		if (!conn->tcp->closed()) linger(conn);
	}

	//応答を送り切ってから閉じる。相手が送信中のボディは少しの間だけ読み捨てる (すぐ閉じると応答が届く前にリセットされる)
	void linger(const std::shared_ptr<Conn>& conn) {
		conn->state = State::Closing;
		conn->in.clear();
		conn->deadline = Clock::now() + std::chrono::milliseconds(kLingerMs);	//送り切ったら on_drain で数え直す
		mark_sent(*conn);
		conn->tcp->end();
	}

	//1 リクエスト 1 行。ボディとクエリは出さない
	void access_log(const Conn& conn, const std::string& handler, int status) const {
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - conn.started).count();
		log.info("access", Json::object({
			{ "reqId", Json(conn.req_id) }, { "method", Json(conn.head.method) }, { "path", Json(path_of(conn.head.target)) },
			{ "handler", Json(handler) }, { "status", Json(status) }, { "ms", Json(ms) },
		}));
	}

	//期限を過ぎた接続を閉じる (ハンドラ実行中は対象外)
	//  応答の送信待ちがある間は期限で切らない。遅くても受け取っている相手には最後まで送り、write_timeout_ms の間まったく進まなければ切る
	void sweep() {
		const auto now = Clock::now();
		const auto stall = std::chrono::milliseconds(options.write_timeout_ms);
		std::vector<std::shared_ptr<Conn>> expired;
		for (const auto& kv : conns) {
			Conn& c = *kv.second;
			if (c.state == State::Handling) continue;
			if (c.state == State::Writing || c.tcp->buffered() > 0) {
				if (c.tcp->sent_bytes() != c.sent_mark) mark_sent(c);
				else if (now - c.sent_at >= stall) expired.push_back(kv.second);
				continue;
			}
			if (c.deadline <= now) expired.push_back(kv.second);
		}
		for (const auto& conn : expired) conn->tcp->close();
	}

	//--- 停止 ---

	void stop_listening() {
		if (listener != kInvalidSocket) {
			loop.remove(listener);
			close_socket(listener);
			listener = kInvalidSocket;
		}
		if (accept_timer) loop.cancel_timer(accept_timer);
		accept_timer = 0;
	}

	//全てをすぐ閉じる。close と、drain の終わり (接続が尽きた・期限が来た) から呼ぶ
	void shutdown() {
		if (in_shutdown) return;	//接続を閉じた通知 (check_drained) から入り直さない
		in_shutdown = true;
		stop_listening();
		if (sweep_timer) loop.cancel_timer(sweep_timer);
		sweep_timer = 0;
		if (drain_timer) loop.cancel_timer(drain_timer);
		drain_timer = 0;
		if (drain_poll_timer) loop.cancel_timer(drain_poll_timer);
		drain_poll_timer = 0;

		std::vector<std::shared_ptr<Conn>> all;
		for (const auto& kv : conns) all.push_back(kv.second);
		for (const auto& conn : all) conn->tcp->close();
		conns.clear();
		upgraded.close();
		in_shutdown = false;

		if (draining && !drain_done) {
			drain_done = true;
			deliver_drained();
		}
	}

	void start_drain(int timeout_ms, std::function<void()> on_drained) {
		if (on_drained) drain_callbacks.push_back(std::move(on_drained));
		if (closed.load() || drain_done) {
			deliver_drained();
			return;
		}
		if (draining) return;	//2 回目以降は最初の期限のまま、終わりの知らせだけ足す
		draining = true;
		stop_listening();

		std::weak_ptr<Impl> weak = shared_from_this();
		drain_timer = loop.set_timer(timeout_ms > 0 ? timeout_ms : 0, [weak] {
			auto self = weak.lock();
			if (!self) return;
			self->drain_timer = 0;
			self->log.warn("http drain timed out", Json::object({
				{ "open", Json(self->conns.size()) }, { "websockets", Json(self->upgraded.live_count()) },
			}));
			self->shutdown();
		});
		upgraded.going_away();

		//次の要求を待っているだけの接続はすぐ閉じる。受信中・処理中・送信中のものは応答まで待つ
		std::vector<std::shared_ptr<Conn>> idle;
		for (const auto& kv : conns) {
			if (kv.second->state == State::Head && !kv.second->receiving) idle.push_back(kv.second);
		}
		for (const auto& conn : idle) conn->tcp->close();
		check_drained();
	}

	//HTTP の接続と WebSocket が尽きたら終える。WebSocket は 1001 の閉じる手順が済むまで待つ
	//  (同じ回で閉じると、送信待ちの 1001 を捨てたり、未読の受信が残ったソケットを RST で閉じたりする)
	void check_drained() {
		if (!draining || drain_done || in_shutdown || !conns.empty()) return;
		if (upgraded.live_count() == 0) {
			shutdown();
			return;
		}
		if (drain_poll_timer) return;
		std::weak_ptr<Impl> weak = shared_from_this();
		drain_poll_timer = loop.set_timer(kDrainPollMs, [weak] {
			if (auto self = weak.lock()) self->check_drained();
		}, true);
	}

	//終わりを知らせる。接続を閉じている最中に呼び出し側のコードを走らせないよう、ループの次の回に回す
	//  ループが動いていなければ呼び出したスレッドでそのまま呼ぶ
	void deliver_drained() {
		std::vector<std::function<void()>> callbacks;
		callbacks.swap(drain_callbacks);
		if (callbacks.empty()) return;
		auto run = [callbacks] {
			for (const auto& cb : callbacks) cb();
		};
		if (loop.in_loop_thread()) loop.post(run);
		else run();
	}
};

HttpServer::HttpServer(EventLoop& loop, HttpServerOptions options) : impl_(std::make_shared<Impl>(loop, std::move(options))) {}

HttpServer::~HttpServer() {
	close();
}

int HttpServer::listen(int port, const std::string& host) {
	const Listener l = listen_tcp(host, port);
	std::shared_ptr<Impl> impl = impl_;
	impl->loop.dispatch_sync([impl, l] {
		impl->listener = l.fd;
		impl->watch_listener();
		const HttpServerOptions& o = impl->options;
		const int shortest = std::min({ o.request_timeout_ms, o.keep_alive_timeout_ms, o.write_timeout_ms });
		const int interval = shortest / 4 < 20 ? 20 : (shortest / 4 > 500 ? 500 : shortest / 4);
		impl->sweep_timer = impl->loop.set_timer(interval, [impl] { impl->sweep(); }, true);
	});
	impl->log.info("http server listening", Json::object({ { "host", Json(host) }, { "port", Json(l.port) }, { "tls", Json(impl->options.tls != nullptr) }, { "routes", Json(impl->current_router()->list().size()) } }));
	return l.port;
}

void HttpServer::set_routes(std::vector<RouteDef> routes) {
	detail::validate_body_limits(impl_->options, routes);
	auto next = std::make_shared<const Router>(std::move(routes), impl_->options.routing);
	std::lock_guard<std::mutex> lock(impl_->router_mu);
	impl_->router = std::move(next);
}

std::vector<RouteDef> HttpServer::routes() const {
	return impl_->current_router()->list();
}

void HttpServer::drain(int timeout_ms, std::function<void()> on_drained) {
	std::shared_ptr<Impl> impl = impl_;
	impl->loop.dispatch([impl, timeout_ms, on_drained] { impl->start_drain(timeout_ms, on_drained); });
}

void HttpServer::close() {
	std::shared_ptr<Impl> impl = impl_;
	if (impl->closed.exchange(true)) return;
	impl->loop.dispatch_sync([impl] { impl->shutdown(); });
	impl->pool.reset();	//実行中のハンドラが終わるのを待つ
}

}
