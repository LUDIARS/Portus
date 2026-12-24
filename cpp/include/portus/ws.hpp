// Domain: realtime-socket
#pragma once
//WebSocket (RFC 6455) のサーバ / クライアント。拡張 (permessage-deflate など) は持たない
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "portus/event_loop.hpp"
#include "portus/http_message.hpp"

namespace portus {

class TcpConn;

enum class Opcode { Continuation = 0x0, Text = 0x1, Binary = 0x2, Close = 0x8, Ping = 0x9, Pong = 0xA };

struct Frame {
	bool fin = true;
	Opcode opcode = Opcode::Text;
	std::string payload;
};

class ProtocolError : public std::runtime_error {
public:
	ProtocolError(const std::string& message, int close_code_) : std::runtime_error(message), close_code(close_code_) {}
	int close_code;
};

//フレームを組み立てる。クライアント送信時は mask = true
std::string encode_frame(Opcode opcode, std::string_view payload, bool mask, bool fin = true);

//受信バイト列からフレームを取り出す。不正なフレームは ProtocolError
class FrameParser {
public:
	//expect_masked: サーバ側は true (クライアントは必ずマスクする)、クライアント側は false
	FrameParser(bool expect_masked, std::size_t max_payload) : expect_masked_(expect_masked), max_payload_(max_payload) {}

	//chunk を足し、揃ったフレームをまとめて返す。途中に不正なフレームがあると、その前に揃ったフレームも返さずに ProtocolError
	std::vector<Frame> push(std::string_view chunk);

	//1 フレームずつ取り出す形。append で足し、next が false を返すまで取り出す。
	//  不正なフレームに当たった next だけが ProtocolError を投げるので、その前のフレームは先に受け取れる (Node の ws と同じ順序)
	void append(std::string_view chunk);
	bool next(Frame& out);	//揃ったフレームがあれば out に入れて true。足りなければ false

private:

	bool expect_masked_;
	std::size_t max_payload_;
	std::string buffer_;
	std::size_t pos_ = 0;
};

std::string accept_key(std::string_view key);	//Sec-WebSocket-Accept の値
std::string generate_key();						//クライアント用の Sec-WebSocket-Key
//サーバ側: アップグレード要求を検証し、問題があれば理由を返す
std::optional<std::string> validate_upgrade(const std::string& method, const Headers& headers);
std::string build_accept_response(std::string_view key);

constexpr std::size_t kDefaultMaxPayload = 1024 * 1024;
constexpr std::size_t kDefaultMaxBuffered = 16 * 1024 * 1024;

//WebSocket 接続 1 本
//  コールバックはイベントループのスレッドで呼ばれる (中でブロックしない。重い処理は ThreadPool へ)
//  send / ping / close / terminate はどのスレッドからでも呼べる
class WebSocket : public std::enable_shared_from_this<WebSocket> {
public:
	enum State { CONNECTING = 0, OPEN = 1, CLOSING = 2, CLOSED = 3 };

	std::function<void()> on_open;	//クライアント接続のみ
	std::function<void(std::string_view data, bool is_binary)> on_message;
	std::function<void(std::string_view data)> on_ping;
	std::function<void(std::string_view data)> on_pong;
	std::function<void(int code, std::string_view reason)> on_close;
	std::function<void(const std::string& message)> on_error;

	//is_client: 自分がクライアントか (送信フレームをマスクする側か)
	WebSocket(EventLoop& loop, bool is_client, std::size_t max_payload);
	~WebSocket();

	void send(std::string_view text);
	void send_binary(std::string_view data);
	void ping(std::string_view data = "");
	void close(int code = 1000, std::string_view reason = "");
	void terminate();
	State ready_state() const;

	//以下はサーバ / クライアントの接続処理が使う (ループスレッド)
	void attach(std::shared_ptr<TcpConn> conn);	//ハンドシェイク済みの接続を結び付けて OPEN にする
	void receive(std::string_view data);		//ハンドシェイクと一緒に届いていた先読み分を渡す
	void fail_connect(const std::string& message);	//接続できなかったことを伝える

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

struct WebSocketServerOptions {
	std::size_t max_payload = kDefaultMaxPayload;	//超過は 1009 で切断
	std::size_t max_buffered = kDefaultMaxBuffered;	//送信待ちがこれを超えた接続は切る (遅い相手にメモリを取られない)
	std::size_t max_connections = 1024;
	int handshake_timeout_ms = 10000;

	//空でなければ、Origin ヘッダ付きの要求はこの中の Origin だけ受ける (それ以外は 403)
	//ブラウザは WebSocket に同一オリジン制限を掛けないので、ローカルサービスでは設定すること
	std::vector<std::string> allowed_origins;
};

//WebSocket サーバ。WebSocket 以外の HTTP 要求には 426 を返す
class WebSocketServer {
public:
	std::function<void(const std::shared_ptr<WebSocket>& ws, const RequestHead& request)> on_connection;

	WebSocketServer(EventLoop& loop, WebSocketServerOptions options = {});
	~WebSocketServer();
	WebSocketServer(const WebSocketServer&) = delete;
	WebSocketServer& operator=(const WebSocketServer&) = delete;

	int listen(int port, const std::string& host = "127.0.0.1");	//待ち受けたポートを返す
	void close();	//待ち受けを止め、全接続を切る

private:
	struct Impl;
	std::shared_ptr<Impl> impl_;
};

constexpr int kDefaultConnectTimeoutMs = 10000;
constexpr std::size_t kMaxClientHandshakeBytes = 16 * 1024;	//クライアントが送る要求・受ける応答のヘッダ部の上限

//connect_websocket の設定
struct WebSocketClientOptions {
	std::size_t max_payload = kDefaultMaxPayload;	//受信メッセージの上限。1 以上。超過は 1009 で切断
	int connect_timeout_ms = kDefaultConnectTimeoutMs;	//接続の開始からハンドシェイク (wss なら TLS も含む) の完了まで。1 以上
	std::string ca_file;	//wss で信頼する CA の PEM ファイル。空なら OS の CA (FetchRequest::ca_file と同じ)

	//Sec-WebSocket-Protocol で提示するサブプロトコル (この順に ", " で連ねて送る)。空なら送らない。
	//  各要素は RFC 6455 の token (英数と !#$%&'*+-.^_`|~ の 1 文字以上)、重複 (大文字小文字を区別せずに比べる) は不可。
	//  提示したときは、応答がその中の 1 つを選んで返さなければ接続失敗 (応答に無い・提示に無い・複数ある)。
	//  WHATWG の WebSocket (Node の undici) と同じ。何も提示しなければ、応答に見出しが無いときだけ接続する
	std::vector<std::string> protocols;

	//ハンドシェイクの要求に足すヘッダ。名前は token、値に CR / LF などの制御文字を含めない。
	//  Host・Connection・Upgrade・Content-Length・Transfer-Encoding・Sec-WebSocket-* は接続処理が決めるので指定できない
	HeaderList headers;
};

//ws:// か wss:// へ接続する。wss では証明書と接続先の名前を必ず検証し、合わなければ接続失敗にする。戻り値はすぐ返り、接続できたら on_open、できなければ on_error と on_close(1006) が呼ばれる
//コールバックは戻り値に対して (ループスレッドで、または run 開始前に) 設定する
//  max_payload は 1 以上 (0 は std::invalid_argument)
std::shared_ptr<WebSocket> connect_websocket(EventLoop& loop, const std::string& url, std::size_t max_payload = kDefaultMaxPayload);

//設定付きで接続する。URL・設定が不正なら std::invalid_argument (接続は始めない)。
//  要求のヘッダ部が kMaxClientHandshakeBytes を超える設定も std::invalid_argument
//  既定の設定は WebSocketClientOptions{} と型を書いて渡す。connect_websocket(loop, url, {}) は上の max_payload 版に
//  解決されて max_payload = 0 になり、std::invalid_argument になる
std::shared_ptr<WebSocket> connect_websocket(EventLoop& loop, const std::string& url, const WebSocketClientOptions& options);

}
