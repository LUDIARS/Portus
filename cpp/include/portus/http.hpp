// Domain: http-server
#pragma once
//HTTP サーバの契約 (ルート定義・要求の文脈・応答) と表駆動ルータ
#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "portus/event_loop.hpp"
#include "portus/http_message.hpp"
#include "portus/http_websocket.hpp"
#include "portus/json.hpp"
#include "portus/log.hpp"
#include "portus/tls.hpp"

namespace portus {

//ステータス・本文・ヘッダを明示した応答。文字列からは text/plain、Json からは JSON の 200 になる
struct Reply {
	int status = 200;
	std::string body;
	HeaderList headers;

	Reply() = default;
	Reply(int status_, std::string body_ = "", HeaderList headers_ = {});
	Reply(const char* text_body);
	Reply(std::string text_body);
	Reply(const Json& data);

	static Reply no_content() { return Reply(204); }
	static Reply bytes(std::string data);	//application/octet-stream
};

Reply json(const Json& data, int status = 200, HeaderList headers = {});
Reply text(std::string body, int status = 200, HeaderList headers = {});
Reply html(std::string body, int status = 200, HeaderList headers = {});

struct RequestContext;
using Handler = std::function<Reply(RequestContext&)>;
//next() でハンドラ (または次のミドルウェア) を呼ぶ。呼ばずに Reply を返せば打ち切り
using Next = std::function<Reply()>;
using Middleware = std::function<Reply(RequestContext&, const Next&)>;

//"モジュール#関数" → 実体。表に載せた名前だけが呼べる
using HandlerTable = std::map<std::string, Handler>;

//ハンドラを通さずにサーバーが返す応答 (未一致・本文上限超過・内部エラー) を組み立てる口。要求のヘッダ部だけを受け取る
//  例外を投げたときや、組み立てた応答のヘッダが不正なときは既定の応答に戻す
using HeadReplyBuilder = std::function<Reply(const RequestHead& head)>;

//ルート定義。表に書いたものだけが到達可能で、上から順に最初に一致したものを使う
//  path:    {name} は文字列変数、{name:number} は数値変数 (整数・小数)、{name:*} は残り全部 (最後の区切りだけに書ける)
//           {name:*} は 0 個以上の区切りを受ける (接頭辞そのものにも空文字で一致する)。値は復号せず受け取ったまま / で繋ぐ
//  handler: 関数、または "モジュール#関数" (HandlerTable から引く)
struct RouteDef {
	std::string method;
	std::string path;
	Handler handler;
	std::string handler_ref;
	Json meta = Json::object();	//ミドルウェアが参照する任意の印 (認証要否など)
	std::string note;
	//この経路の本文上限。ヘッダ部の Content-Length で判定し、本文を読む前に 413 を返す (受付判定 admit の後)
	//  無ければ HttpServerOptions::max_body_bytes。HttpServerOptions::max_route_body_bytes を超える値は
	//  HttpServer の生成・set_routes で std::invalid_argument (黙って切らない)
	std::optional<std::size_t> max_body_bytes;
	//この経路で本文上限を超えたときの応答。無ければ HttpServerOptions::body_too_large
	HeadReplyBuilder body_too_large;
	//false ならボディを ctx.query へ足さない (フォームとして読むと意味の無いキーが増える multipart など)。ctx.body はそのまま
	bool should_merge_body = true;

	RouteDef(std::string method_, std::string path_, Handler handler_, Json meta_ = Json::object(), std::string note_ = "");
	RouteDef(std::string method_, std::string path_, const char* handler_ref_, Json meta_ = Json::object(), std::string note_ = "");
	RouteDef(std::string method_, std::string path_, std::string handler_ref_, Json meta_ = Json::object(), std::string note_ = "");

	//表の 1 行に書き足すための補助。自分を返す
	RouteDef& with_body_limit(std::size_t bytes, HeadReplyBuilder too_large = {});
	RouteDef& without_body_merge();

	std::string handler_name() const { return handler_ref.empty() ? "fn" : handler_ref; }
};

//クエリ文字列で key が最初に現れたときの値 (先勝ち)。target は要求行のターゲット (パス + クエリ)
//  + は空白、%xx は復号し、不正な % 列はそのまま残す (parse_query_string と同じ)。key が無ければ nullopt
std::optional<std::string> first_query_value(std::string_view target, std::string_view key);

//1 リクエストの文脈。ハンドラは既定ではワーカースレッドで呼ばれる (ブロックしてよい)
//Thread-safety: thread-compatible (disconnected だけは、イベントループのスレッドが書くのを、いつでも読んでよい)
struct RequestContext {
	std::string req_id;
	std::string method;
	std::string path;				//クエリを除いたパス。パーセント復号しない
	std::string target;				//要求行のターゲット (パス + クエリ) を受け取ったまま。署名の対象などに使う
	std::string remote_addr;
	std::string local_addr;			//接続を受けたこちら側のアドレス。複数のネットワークに居るホストで、どこから届いたかを見分ける。取れなければ空
	Headers headers;
	std::shared_ptr<const RouteDef> route;
	Json params = Json::object();	//パス変数だけ
	Json query = Json::object();	//クエリ + ボディ (JSON オブジェクト / フォーム) + パス変数。同じキーはパス変数が勝つ
	std::string raw_query;			//生のクエリ文字列 (? より後、デコード前)。? が無ければ空。同じキーの扱いを自分で決めたいハンドラ向け
	std::string body;				//生のボディ (POST / PUT / PATCH / DELETE 以外は空)
	Json state = Json::object();	//受付判定・ミドルウェア間の受け渡し
	Logger log;
	//接続が閉じたときにイベントループのスレッドが立てる (相手の切断・期限切れ・サーバーの停止)
	std::shared_ptr<const std::atomic<bool>> disconnected;

	//長い処理の途中で見て、応答を受け取る相手がもういなければ打ち切れる
	bool client_disconnected() const { return disconnected && disconnected->load(); }
	//ctx.query (後勝ちで、ボディ・パス変数とも混ざる) とは別に、クエリの最初の値を読む
	std::optional<std::string> query_first(std::string_view key) const { return first_query_value(target, key); }
};

struct RouteMatch {
	std::shared_ptr<const RouteDef> def;
	Json params;
	Json query;
	std::string raw_query;	//? より後 (デコード前)。? が無ければ空
};

//クエリ文字列をオブジェクトにする (__proto__ などのキーは捨てる)。同じキーは後勝ち
Json parse_query_string(std::string_view qs);

//ボディを dst へ足す。JSON オブジェクトを優先し、JSON でなければ x-www-form-urlencoded として読む
//  skip に載っているキー (パス変数) は上書きしない
void merge_body(Json& dst, std::string_view text, const Json& skip = Json::object());

//ルータの照合の仕方。既定は従来どおり
struct RouterOptions {
	//true: 末尾スラッシュと空の区切りを区別する (/a と /a/ と //a は別のパス。Hono の既定と同じ)。表のパスは / で始める
	//false: 空の区切りを捨ててから比べる
	bool strict_paths = false;
	//true: HEAD を GET のルートでも受ける (応答の本文は送らない)。表の上から順に、HEAD か GET で最初に一致した行を使う
	bool head_uses_get = false;
};

//表駆動のルータ。表に書いたものだけが一致し、親ルートへのフォールバックはしない
class Router {
public:
	//不正なメソッド・ハンドラ名・パス (最後以外の {name:*}、strict で / 始まりでない) は std::invalid_argument
	explicit Router(std::vector<RouteDef> defs, RouterOptions options = RouterOptions());

	//URL (パス + クエリ) を解決する
	std::optional<RouteMatch> match(std::string_view method, std::string_view url) const;

	//メソッドを問わず、表のどれかの行のパスに一致するか (CORS の preflight に答えるかの判定)
	bool has_path(std::string_view url) const;

	//ルート表をそのまま返す (一覧 API などで公開できるように)
	std::vector<RouteDef> list() const;

	const RouterOptions& options() const { return options_; }

private:
	struct Segment {
		bool is_param = false;
		bool is_number = false;
		bool is_rest = false;	//{name:*}。残りの区切りを / で繋いで受け取る
		std::string text;	//リテラル、または変数名
	};
	struct Compiled {
		std::shared_ptr<const RouteDef> def;
		std::vector<Segment> segments;
	};
	//要求のパスの区切り 1 つ。固定の区切りと変数は復号した値で、{name:*} は受け取ったままの値で照合する
	struct PathPart {
		std::string raw;
		std::string decoded;
		bool decodable = false;	//不正な % 列・UTF-8 なら false (固定の区切りと変数には一致させない)
	};

	std::vector<PathPart> split_target(std::string_view url) const;
	static bool match_segments(const Compiled& route, const std::vector<PathPart>& parts, Json& params);

	RouterOptions options_;
	std::vector<Compiled> routes_;
};

//全応答に付ける CORS の見出しと、OPTIONS の preflight への 204
struct CorsOptions {
	//全応答の Access-Control-Allow-Origin。"*" 以外の値なら Vary: Origin も付ける
	std::string allow_origin = "*";
	//preflight の Access-Control-Allow-Methods。"," で繋いで返す (既定は Hono の cors と同じ)
	std::vector<std::string> allow_methods = { "GET", "HEAD", "PUT", "POST", "DELETE", "PATCH" };
	//preflight で Access-Control-Request-Headers を返すときの要素数の上限。超えたら Access-Control-Allow-Headers を返さない
	std::size_t max_request_headers = 100;
};

struct HttpServerOptions {
	std::vector<RouteDef> routes;
	HandlerTable handlers;
	std::vector<Middleware> middlewares;
	Logger log;

	std::size_t max_body_bytes = 1024 * 1024;	//上限を書いていないルートと、表に無い要求の本文上限。超えたら 413
	//RouteDef::max_body_bytes に書ける最大値。無ければ max_body_bytes
	//  大きな本文を受ける経路だけを上げるためのもの (全体の既定を上げると、上限の無い全経路が同じ大きさを溜めうる)
	//  max_body_bytes より小さい値は HttpServer の生成で std::invalid_argument
	std::optional<std::size_t> max_route_body_bytes;
	std::size_t max_header_bytes = 16 * 1024;	//超えたら 431
	std::size_t max_connections = 1024;			//超えた接続は受けてすぐ閉じる
	std::size_t worker_threads = 4;				//ハンドラを動かすスレッド数。0 ならループスレッドで直接動かす (ブロックしないハンドラだけの構成向け)
	std::size_t max_pending = 1024;				//ワーカー待ちの上限。溢れたら 503 (応答は server_busy で替えられる)
	int request_timeout_ms = 30000;				//要求を受け切るまでの上限 (遅延送信で接続を占有されない)
	int keep_alive_timeout_ms = 5000;			//応答後、次の要求を待つ時間
	int write_timeout_ms = 30000;				//応答の送信がまったく進まないまま待つ上限 (読まない相手に接続を占有されない)

	//空でなければ Host ヘッダ (ポートを除く) がこの中に無い要求を 421 で拒否する
	//ローカルサービスを直接ブラウザから叩ける場所で動かすときの DNS リバインディング対策
	std::vector<std::string> allowed_hosts;

	//設定した場合、HTTP と WebSocket に max_connections を共用する。
	std::optional<WebSocketUpgradeOptions> websocket_upgrade;

	//設定した場合、受けた接続をすべて TLS で包む (HTTPS。websocket_upgrade も wss になる)。平文の要求は受けない
	//  ハンドシェイクも request_timeout_ms の内に終える必要がある
	std::shared_ptr<const TlsServerContext> tls;

	//パスの照合 (末尾スラッシュの区別・HEAD を GET で受けるか)。set_routes にも同じものを使う
	RouterOptions routing;

	//ルートが一致した要求の受付判定 (認証・流量制限など)。ヘッダ部まで読み、本文を読む前にイベントループのスレッドで呼ぶ
	//  本文上限の判定 (413) より先に呼ぶので、上限を超える要求も受付判定を通る (Node の requireAuth → レート制限 → bodyLimit の順)
	//  上限を先にしたい経路では、ctx.route を見て nullopt を返し、検査をハンドラ側に置く
	//  ブロックする処理は置かないこと。Reply を返すとハンドラへ進まずにその応答を返し、本文が残っていれば読まずに接続を閉じる
	//  nullopt なら本文上限を判定し、本文を受けてミドルウェアとハンドラへ進む。ctx.state に書いた値はハンドラへ引き継ぐ (ctx.body はまだ空)
	std::function<std::optional<Reply>(RequestContext& ctx)> admit;

	//表に一致しない要求への応答 (既定 404 "not found.")。応答の形を変えるだけで、別のルートへは回さない (イベントループで呼ぶ)
	HeadReplyBuilder not_found;
	//本文上限を超えた要求への応答 (既定 413 "payload too large.")。ルートの body_too_large が優先 (イベントループで呼ぶ)
	HeadReplyBuilder body_too_large;
	//ハンドラ・受付判定の例外と、応答ヘッダの不正に返す応答 (既定 500 "internal error.")
	//  ワーカーとイベントループのどちらのスレッドからも呼ばれる。状態を持たない関数にする
	HeadReplyBuilder internal_error;
	//ワーカー待ちが max_pending を超えたときに返す応答 (既定 503 "server busy.")。呼ぶ側が読める JSON や Retry-After を返すためのもの
	//  混んでいる最中にイベントループで呼ぶので、すぐ返る関数にする。ハンドラはまだ動いていない
	HeadReplyBuilder server_busy;

	//設定すると全応答 (404・413・500・拒否を含む) に CORS の見出しを付け、表にあるパスへの OPTIONS に 204 で答える
	//  OPTIONS を明示した行が一致すれば、その行が先に使われる
	std::optional<CorsOptions> cors;

	//true: 来た X-Request-Id が 1〜200 文字の表示できる ASCII (空白を含まない) なら、UUID を作らずにその値を要求の ID にする
	//  ログ・RequestContext::req_id・応答の x-request-id のすべてに同じ値が入り、プロキシの前後のログを突き合わせられる
	//  値は相手が自由に決めるので、一意とは限らない。権限や重複の判断には使わない
	bool accept_request_id = false;

	//true: ハンドラの実行中も接続を読み続け、相手が閉じたら RequestContext::disconnected を立てて応答を捨てる (Node と同じ)
	//false (既定): 実行中は読み止める。disconnected は接続のエラー・期限切れ・サーバーの停止で閉じたときに立つ
	bool watch_client_close = false;
};

//HTTP/1.1 サーバ。入出力はイベントループ、ハンドラはワーカースレッドで動く
//EventLoop より先に close (または破棄) すること
class HttpServer {
public:
	HttpServer(EventLoop& loop, HttpServerOptions options);
	~HttpServer();
	HttpServer(const HttpServer&) = delete;
	HttpServer& operator=(const HttpServer&) = delete;

	//待ち受けたポートを返す (port = 0 で空きポート)
	//  host: "127.0.0.1" (既定) / "0.0.0.0" は全 IPv4 / "::" は全 IPv6 と IPv4 (IPV6_V6ONLY を外す)
	int listen(int port, const std::string& host = "127.0.0.1");
	void set_routes(std::vector<RouteDef> routes);	//次の要求から新しい表を使う。不正な表は例外で、前の表のまま
	std::vector<RouteDef> routes() const;

	//正常停止。待ち受けをやめ、受信中・処理中の要求には応答を送り切ってから接続を閉じる
	//  待機中の keep-alive 接続はすぐ閉じ、以後の応答は connection: close で返す。新しい WebSocket の切り替え要求は 503
	//  WebSocket には 1001 を送り、閉じる手順が終わるまで待つ (相手が応じなければ WebSocket 自身の close 待ち 5 秒で切る)
	//  timeout_ms を過ぎたら残りの接続と WebSocket をすぐ閉じる。on_drained は終わったときにイベントループのスレッドで呼ぶ
	//  どのスレッドからでも呼べる。ワーカーの合流は close で行う (drain の後にも close を呼ぶ)
	void drain(int timeout_ms, std::function<void()> on_drained = {});

	//待ち受けと全接続をすぐ閉じ、実行中のハンドラの終了を待つ。実行中のハンドラの応答は送らない
	void close();

private:
	struct Impl;
	std::shared_ptr<Impl> impl_;
};

}
