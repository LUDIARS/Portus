# Portus C++

Portus の C++23 実装。TypeScript 版 (`../src`) と同じ決め事 ([DESIGN.md](../DESIGN.md)) を、Node を載せずに動く静的ライブラリ `libportus` として提供する。

- **目的 1: メモリ。** 常駐するローカルサービス (Memoria など) 1 つごとに V8 を抱えない。待機時 約 6MB (Node 版は約 62MB、下の計測)
- **目的 2: サプライチェーン。** OpenSSL と LUDIARS 共通の Lorica をセットアップ時に用意する。Portus のビルド時には何も取得しない
- 高度な実装はしない。入出力は `poll` の単一イベントループ、ブロックする処理はワーカースレッド、という単純な形に留める

TypeScript 版を点検して見つけた点と、C++ 版での扱いは [docs/cpp-review.md](../docs/cpp-review.md)。

## 構成

```
イベントループ (1 スレッド, poll)          ワーカースレッド (既定 4)
  接続の受け入れ / 読み書き / タイマー        ハンドラ + ミドルウェア (ブロックしてよい)
  HTTP の解析・ルーティング  ── 要求 ──▶     Redis / fetch / S3 / Push / PostgreSQL の呼び出し
  WebSocket のフレーム処理   ◀── 応答 ──
  WebSocket のコールバック                  ログ書き込みスレッド (1)
```

- 遅いハンドラがあっても、イベントループは止まらない (他の要求・WebSocket はすぐ応える)
- イベント駆動は踏襲: WebSocket は `on_message` などのコールバック、HTTP は表に載せたハンドラ
- `worker_threads = 0` にすると、ハンドラをイベントループ上で直接動かす (ブロックしないハンドラだけの構成向け)

| ヘッダ | 中身 | TypeScript 版 |
|---|---|---|
| `portus/http.hpp` | 表駆動ルータ、HTTP/1.1 サーバ、ミドルウェア、ボディ上限。選択式で厳密なパス照合・HEAD・`{name:*}`・ルートごとの本文上限と受付判定・404/413/500 の差し替え・CORS・切断の印・正常停止 ([仕様](../spec/feature/http-server-routing.md)) | `http` |
| `portus/tls.hpp` | TLS の待ち受け (HTTPS / wss のサーバ側) | (Node の `https`) |
| `portus/tls_mutual.hpp` | [両端が証明書を示し合う TLS 1.3](../spec/feature/tls-mutual.md)。サービス間の接続用。相手を確かめる関数を渡す | なし |
| `portus/tls_roots.hpp` | [OS が信頼する認証局](../spec/feature/tls-system-roots.md)を `SSL_CTX` に読ませる。fetch と wss はこれを使う。Windows では、手元に無い根を Windows に聞く | (Node が同梱する認証局) |
| `portus/http_static.hpp` | [静的配信](../spec/feature/http-content.md)。起動時に列挙したファイルごとの GET/HEAD ルート、MIME 表、`Last-Modified`、単一 `Range`。ディスクを同期で読むので `worker_threads` は 1 以上で使う | なし |
| `portus/http_cookie.hpp` | [Cookie](../spec/feature/http-content.md) の解析と `Set-Cookie`・削除の組み立て (hono/cookie と同じ規則) | なし |
| `portus/markup.hpp` | [HTML の組み立て](../spec/feature/html-markup.md)。ひな形をコンパイル時に検査し、値を本文・属性・アドレスのどこに入るかに合わせてエスケープする。C++20 以降が要る | なし |
| `portus/http_multipart.hpp` | [multipart/form-data](../spec/feature/http-content.md) の解析。部分数・ヘッダ部・値長に上限、Lorica の `input_budget` に計上、ファイルは本文内の範囲 | なし |
| `portus/stop_signal.hpp` | 停止の合図 (SIGINT / SIGTERM、Windows のコンソール制御) を 1 回だけイベントループへ渡す ([仕様](../spec/feature/http-server-routing.md)) | なし |
| `portus/ws.hpp` | WebSocket サーバ / クライアント (RFC 6455)。クライアントは[サブプロトコル・追加ヘッダ・接続の期限](../spec/feature/net-cancel-ws-protocol.md)を指定できる | `ws` |
| `portus/cbor.hpp` `service_frame.hpp` `chain_unit_id.hpp` `chain_message.hpp` | [サービス間通信の核](../spec/feature/service-chain.md)。フレームの分割と組み立て、厳しい CBOR、ステートフルプロセスチェーンのメッセージ。入出力を持たない | なし |
| `portus/chain_tree.hpp` `chain_host.hpp` `chain_envelope_split.hpp` `chain_call.hpp` | 同じ核の、[作業の木・受付と push・呼ぶ側の追跡](../spec/feature/service-chain.md)。時刻を引数で受け、1 つのスレッドから使う | なし |
| `portus/chain_json.hpp` | 同じ核を、[画面と子プロセスへ JSON で運ぶ形](../spec/feature/service-chain.md#画面と子プロセスでの使い方)。HTTPS、WebSocket、一行ずつの JSON の読み書き。入出力を持たない | なし |
| `portus/service_trust.hpp` `service_session.hpp` | [サービスどうしの相互認証](../spec/feature/service-access.md)。登録の一覧で相手の鍵、要求の資格、利用者の証明を確かめ、認証局との常時セッションを保つ。運び方は持たない | なし |
| `portus/push.hpp` | Web Push 送信 (VAPID + aes128gcm) | `push` |
| `portus/aws.hpp` | SigV4 署名、S3 PutObject、認証情報チェーン | `aws` |
| `portus/redis.hpp` | Redis クライアント (RESP2) | `redis` |
| `portus/mqtt.hpp` | MQTT 3.1.1 の購読用クライアント (QoS 0 / 1、keep-alive、自動再接続) | (なし。npm `mqtt` の置き換え) |
| `portus/ai.hpp` | OpenAI / Anthropic / Gemini / Notion の薄いクライアント | `ai` |
| `portus/net.hpp` | タイムアウト・[取り消しの印](../spec/feature/net-cancel-ws-protocol.md)・リダイレクト禁止・証明書検証付きの HTTP(S) クライアント | `net` |
| `portus/log.hpp` | 構造化ロガー (レベル trace〜fatal / JSON / 日別ファイル / 秘匿キーのマスク) | `log` |
| `portus/vestigium.hpp` | [Vestigium 形式の日別ログ](../spec/feature/vestigium-augur.md) (`<logs>/<service>/YYYY-MM-DD.jsonl`、64KiB の切り詰め、追記専用で並行した書き手と行を混ぜない、自サービスだけの保持期間の掃除) | なし (Vestigium の `install`) |
| `augur/contract_runtime.hpp` | [Augur 契約の C++ 実行時](../spec/feature/vestigium-augur.md) (版 3、Actio と同じ。`contracts.jsonl` へ観測を書き、JST の日付で退避)。`augur contracts runtime sync` の生成物で手で直さない | なし |
| `portus/file_follow.hpp` | [ファイル追従](../spec/feature/file-follow.md)。識別子、開いた時点の長さ、改行単位の有界読み取り | なし |
| `portus/db.hpp` `keyset.hpp` | ドライバ非依存の DB 契約 (行・列名と型 OID・影響行数・SQLSTATE 付きの拒否) とキーセットのページ読み | なし |
| `portus/postgres.hpp` `postgres_transaction.hpp` | [PostgreSQL 接続層](../spec/feature/postgres.md)。任意ターゲット `portus::postgres` (libpq があるときだけ作る)。方針を引数にした期限付きプールと停止、advisory lock と SAVEPOINT 付きのトランザクション。呼び出しはブロックするのでワーカースレッドから使う | なし |
| `portus/json.hpp` | [JSON](../spec/feature/json-stringify.md)。出力は `JSON.stringify` と同じ (数値の最短表記・エスケープ・キーの順・対にならないサロゲート)、解析にバイト数・値の数・深さ・Lorica の `input_budget` の上限 (失敗の理由は `JsonLimitError::limit()`) | (Node 組み込みの `JSON`) |
| `portus/paseto.hpp` `paseto_refresh.hpp` | [PASETO v4.public の検証](../spec/feature/crypto-paseto.md) (署名・claim)、鍵配布 JSON の読み取り、スレッド間で共有できる公開鍵の集合、取得関数と周期を受ける公開鍵の定期取得 | なし |
| `portus/text.hpp` | [JS と同じ値になる文字列処理](../spec/feature/crypto-paseto.md): ISO 8601 の解析 (`Date.parse`。地方時は呼び出し側の変換で読む)、`Number()`、WHATWG UTF-8 decode、UTF-16 長、`trim` (`util.hpp` の `iso_time` は `toISOString` と同じ形) | なし |
| `portus/env.hpp` `id.hpp` `crypto.hpp` | `.env`、UUID v4、OpenSSL の薄い包み (Ed25519 検証・PEM の公開鍵・定数時間比較・厳密な base64url と 16 進の復号・Node と同じ寛容な base64 の復号を含む) | `env` `id` |
| `portus/event_loop.hpp` `thread_pool.hpp` `tcp_conn.hpp` | イベントループ、ワーカー、非ブロッキング接続 | (Node 本体) |

ホットリロード (`hot` / `portus-dev`) は移していない。ESM の読み直しに依存した開発専用の機能で、C++ では再ビルドして再起動する。ルート表だけは `HttpServer::set_routes` で止めずに差し替えられる。

## ビルド

C++23 コンパイラ、CMake 3.24 以上、OpenSSL 3.x の開発パッケージ、Lorica 0.1 の CMake パッケージが必要。Lorica を別の場所にインストールした場合は `-DCMAKE_PREFIX_PATH=<インストール先>` で指定する。

```
cmake -S cpp -B cpp/build -DCMAKE_BUILD_TYPE=Release
cmake --build cpp/build
ctest --test-dir cpp/build --output-on-failure    # 外部サービス不要
```

サービス側からは `add_subdirectory(<portus>/cpp)` して `target_link_libraries(app PRIVATE portus::portus)`。

サービス間の接続に使う鍵は、道具 [`portus-service-key`](../spec/feature/service-key.md) で作る (`PORTUS_BUILD_TOOLS`。Portus だけをビルドするときに既定で入る)。

PostgreSQL 接続層 `portus::postgres` は libpq が要る任意ターゲット。`PORTUS_WITH_POSTGRES` が `AUTO` (既定) なら libpq が見つかったときだけ作り、`ON` なら必須 (見つからなければ構成を失敗させる)、`OFF` なら作らない。`portus::portus` は libpq に依存しない。Windows では `-DPostgreSQL_ROOT="C:/Program Files/PostgreSQL/<版>"` を渡す (テストの実行時に `libpq.dll` の場所を `PATH` の先頭に足す。`AUTO` で DLL が見つからなければ `PATH` を変えずに続け、`ON` なら構成を失敗させる)。テストは別の実行ファイル `portus_postgres_tests` (DB 不要)。実 DB を使う `portus_postgres_live_tests` は `-DPORTUS_POSTGRES_LIVE_TESTS=ON` のときだけ CTest に載り、接続先を実行時の `PORTUS_POSTGRES_TEST_URL` から読む。

| 環境 | 状態 |
|---|---|
| Linux (gcc 13 / clang 18) | テスト全通過。ASan + UBSan、TSan でも通過 |
| Windows (Winsock) | コードは `#ifdef _WIN32` で対応済み。MinGW-w64 で OpenSSL に依存しないファイルの構文・型検査のみ実施。**実機でのビルドと実行は未確認** |
| macOS (Apple clang、arm64) | CI で全テスト通過。Xcode 26 以降が要る (下記) |

macOS では、Lorica (`bf6e494` 以降) を `-DLORICA_BUILD_PROTECTION=OFF` で用意し、OpenSSL は Homebrew の `openssl@3` を使う。

```
brew install cmake ninja openssl@3
cmake -S <lorica> -B lorica-build -DCMAKE_BUILD_TYPE=Release -DLORICA_BUILD_PROTECTION=OFF
cmake --build lorica-build && cmake --install lorica-build --prefix <インストール先>
cmake -S cpp -B cpp/build -G Ninja "-DCMAKE_PREFIX_PATH=<インストール先>;$(brew --prefix openssl@3)"
```

- Xcode 26 以降が要る (`std::jthread` を持つ libc++)。できたものは macOS 13.3 以降で動かせる (`CMAKE_OSX_DEPLOYMENT_TARGET`。浮動小数の `std::to_chars` の下限)。
- Lorica の強化 (`lorica_harden_target`) は macOS に対応しないので付かない。コンパイラの既定のまま作り、構成時にそう表示する。Windows と Linux ではこれまでどおり必ず付ける。
- 浮動小数の `std::from_chars` は macOS 26 からなので、`src/core/read_float.cpp` が `strtod_l` ("C" ロケール) で代える。値と範囲外の扱いは同じ。

## HTTP

```cpp
#include "portus/http.hpp"
using namespace portus;

EventLoop loop;

HttpServerOptions options;
options.log = logger_from_env("app").child("http");
options.allowed_hosts = { "127.0.0.1", "localhost" };   // DNS リバインディング対策 (下記)

// "モジュール#関数" で参照するハンドラ。表に載せた名前だけが呼べる
options.handlers["user#byId"] = [](RequestContext& ctx) -> Reply {
	return Json::object({ { "id", ctx.params.at("id") } });
};

// 表に書いたものだけが到達可能。上から順に評価し、最初に一致したものを使う
options.routes = {
	{ "GET",  "/user/{id:number}", "user#byId" },
	{ "POST", "/login", [](RequestContext& ctx) -> Reply { return ctx.query; }, Json::object({ { "public", true } }) },
	{ "GET",  "/health", [](RequestContext&) -> Reply { return "ok"; }, Json::object({ { "public", true } }) },
};

// 認証などはミドルウェアで足す。next() を呼ばずに返せば打ち切り
options.middlewares.push_back([](RequestContext& ctx, const Next& next) -> Reply {
	if (!ctx.route->meta.at("public").as_bool() && !ctx.headers.find("authorization")) return text("unauthorized", 401);
	return next();
});

HttpServer http(loop, std::move(options));
http.listen(8080);   // 既定の待ち受けは 127.0.0.1
loop.run();
```

ハンドラは `Reply(RequestContext&)`。`ctx.query` はクエリ・ボディ (JSON オブジェクト / フォーム)・パス変数をまとめたもので、`ctx.params` はパス変数だけ。 `ctx.raw_query` は `?` より後の生のクエリ文字列 (デコード前、`?` が無ければ空) で、同じキーの扱い (先勝ちなど) をハンドラで決めたいときに使う。`ctx.remote_addr` は相手の、`ctx.local_addr` は接続を受けたこちら側のアドレスで、複数のネットワークに居るホストがどこから届いた要求かを見分けるのに使う。

| 戻り値 | 応答 |
|---|---|
| `json(data, status)` / `text(...)` / `html(...)` / `Reply(status, body, headers)` | そのまま |
| `Reply::no_content()` | 204 |
| 文字列 | 200 text/plain |
| `Json` | 200 JSON |
| `Reply::bytes(data)` | 200 application/octet-stream |

既定の安全動作:

| 項目 | 既定 |
|---|---|
| 待ち受け | `127.0.0.1` |
| ボディ | 1MiB、超過 413。`Transfer-Encoding` 付きの要求は 411 (長さの解釈違いによる要求の紛れ込みを作らない) |
| ヘッダ | 16KiB / 100 行、超過 431。名前の後ろの空白・行の折り返し・食い違う `Content-Length` は 400 |
| 時間 | 要求を受け切るまで 30 秒、応答後の待機 5 秒 (応答を送り切ってから数える) |
| 応答の送信 | 送り切るまで同じ接続の次の要求は読まない。送信がまったく進まないまま 30 秒 (`write_timeout_ms`) で切る。遅くても受け取っている相手は切らない |
| 同時接続 | 1024。ワーカー待ち 1024 件を超えたら 503 |
| 応答ヘッダ | 改行などを含む値は送らず 500 (応答の分割を防ぐ) |
| ハンドラの例外 | 500 `internal error.` + エラーログ。全応答に `x-request-id` |
| キー | `__proto__` `constructor` `prototype` は取り込まない (応答を受ける JS 側の保護) |

`allowed_hosts` と WebSocket の `allowed_origins` は既定では空 (検査なし) で、TypeScript 版と同じ動きになる。**ブラウザのある PC で動かすローカルサービスでは両方を設定する。** 設定しないと、悪意のあるページから `127.0.0.1` のサービスを呼べる (DNS リバインディング / Cross-Site WebSocket Hijacking)。

選択式の動作 (既定は上のとおり): `routing.strict_paths` (末尾スラッシュを区別)、`routing.head_uses_get`、表の最後の区切りの `{name:*}` (0 個以上の残りを受け取ったまま受ける)、`RouteDef::with_body_limit` (本文を読む前の 413 と応答の差し替え。`max_route_body_bytes` まで上げられ、上限を書かない経路は `max_body_bytes` のまま)、`admit` (本文上限より先に呼ぶ受付判定)、`not_found` / `body_too_large` / `internal_error` (応答の差し替え。別のルートへは回さない)、`cors`、`watch_client_close`、`ctx.target` / `ctx.query_first`、`Headers::combined`。待ち受けは `listen(port, "0.0.0.0")` で全 IPv4、`"::"` で IPv6 と IPv4 の両方。正常停止は `HttpServer::drain` と `StopSignal`。詳細は [HTTP サーバーの照合・本文上限・応答の差し替え・正常停止](../spec/feature/http-server-routing.md)。

## HTTPS (TLS の待ち受け)

`HttpServerOptions::tls` に証明書チェーンと秘密鍵 (PEM の文字列) から作った `TlsServerContext` を渡すと、受けた接続をすべて TLS で包む。
平文の要求は受けない。`websocket_upgrade` を設定していれば WebSocket も wss になる。

```cpp
#include "portus/tls.hpp"

HttpServerOptions options;
//PEM はファイルに置かず、環境変数などから注入する運用を想定して文字列で受け取る。読めない・鍵が対でないときは std::invalid_argument
options.tls = TlsServerContext::from_pem(certificate_chain_pem, private_key_pem);
HttpServer https(loop, std::move(options));
https.listen(8443, "0.0.0.0");
```

| 項目 | 既定 |
|---|---|
| プロトコル | TLS 1.2 以上。再交渉なし、セッションキャッシュなし |
| ハンドシェイク | `request_timeout_ms` の内に終えなければ閉じる。TLS として壊れた入力は閉じる |
| 入出力 | OpenSSL のメモリ BIO を通す。ソケットの読み書き・送信待ちの上限・読み止めは平文のときと同じ |
| 閉じ方 | `Connection: close` などで閉じるときは close_notify を送ってから閉じる |
| PEM の上限 | 256 KiB、チェーンの証明書は 16 枚まで |

## WebSocket

HTTP と同じポートで受けるには `HttpServerOptions::websocket_upgrade` を設定する。認可コールバックと Actio 向けの組み込み例は [共有待ち受けの仕様](../spec/feature/shared-http-websocket.md) を参照。

```cpp
#include "portus/ws.hpp"

WebSocketServerOptions ws_options;
ws_options.max_payload = 64 * 1024;
ws_options.allowed_origins = { "http://localhost:8080" };
WebSocketServer wss(loop, ws_options);
wss.on_connection = [](const std::shared_ptr<WebSocket>& ws, const RequestHead& request) {
	std::weak_ptr<WebSocket> weak = ws;
	ws->on_message = [weak](std::string_view data, bool is_binary) {
		if (auto s = weak.lock()) s->send("echo:" + std::string(data));
	};
	ws->on_close = [](int code, std::string_view reason) {};
};
wss.listen(3000);

auto client = connect_websocket(loop, "ws://127.0.0.1:3000/");
client->on_open = [weak = std::weak_ptr<WebSocket>(client)] { if (auto c = weak.lock()) c->send("hello"); };
```

- `send` / `send_binary` / `ping` / `close` / `terminate` / `ready_state` と、`on_open` / `on_message` / `on_ping` / `on_pong` / `on_close` / `on_error`
- コールバックはイベントループのスレッドで呼ばれる。中でブロックしない (重い処理は `ThreadPool` へ)。`send` などはどのスレッドからでも呼べる。実行中のコールバックから `on_message` などを差し替えてよい
- ペイロード 1MiB 超過は 1009、マスク無し・RSV・不正な UTF-8・不正な close フレームは切断
- 送信待ちが 16MiB を超えた接続は切る (読まない相手にメモリを取られない)
- クライアントは `ws://` と `wss://`。`wss://` は証明書と接続先の名前を必ず検証する。社内の CA は `WebSocketClientOptions::ca_file` に渡す
- `connect_websocket(loop, url, WebSocketClientOptions)` で `protocols` (`Sec-WebSocket-Protocol`。提示したら、応答はその中の 1 つを返さなければ接続失敗)・`headers` (CR / LF と `Host`・`Upgrade`・`Sec-WebSocket-*` などは不可)・`connect_timeout_ms` (既定 10 秒)・`max_payload` (1 以上) を渡せる。要求のヘッダ部は 16KiB まで。既定の設定は `WebSocketClientOptions{}` と書く (`{}` だけだと `max_payload` 版の 0 になり `std::invalid_argument`) ([仕様](../spec/feature/net-cancel-ws-protocol.md))
- `connect_websocket` はホスト名の解決 (getaddrinfo) をイベントループのスレッドで行い、その間ループが止まる。接続先は IP アドレスか `localhost` にするか、起動時に呼ぶ

## MQTT

```cpp
#include "portus/mqtt.hpp"

MqttOptions mqtt_options;
mqtt_options.url = "mqtt://localhost:1884";	//既定ポート 1883
mqtt_options.client_id = "memoria-owntracks";
mqtt_options.username = "...";	//空なら送らない
mqtt_options.password = "...";

auto mqtt = MqttClient::create(loop, mqtt_options);	//URL・設定が不正なら std::invalid_argument
std::weak_ptr<MqttClient> weak = mqtt;
mqtt->on_connect = [weak] {
	//購読は接続をまたいで覚えないので、接続のたびに張り直す
	if (auto c = weak.lock()) c->subscribe("owntracks/+/+", 1, [](bool ok) {});
};
mqtt->on_message = [](std::string_view topic, std::string_view payload) {};	//QoS 1 は戻った後に PUBACK
mqtt->on_reconnect = [] {};
mqtt->on_close = [] {};
mqtt->on_error = [](const std::string& message) {};
mqtt->start();
//終了時
mqtt->end();	//DISCONNECT を送って閉じ、再接続をやめる
```

- 使う分だけ: CONNECT (clean session、username / password)、SUBSCRIBE、受信 PUBLISH の QoS 0 / 1、PINGREQ、DISCONNECT。送信 PUBLISH・QoS 2・will・MQTT 5 は持たない
- 切れたら `reconnect_ms` (既定 5 秒) 後に繋ぎ直す。CONNACK で断られても同じ間隔で繋ぎ直す (空回りしない)
- `connect_timeout_ms` (既定 10 秒) は TCP 接続から CONNACK まで。`keep_alive_sec` の間何も送らなければ PINGREQ、1.5 倍の間何も届かなければ切れたとみなす
- パケットは 1MiB (`max_packet_bytes`) まで。超えるもの・QoS 2・壊れたパケット・不正な UTF-8 のトピックは、接続を捨てて繋ぎ直す
- `mqtt://` だけ。`mqtts://` は持たない (TLS はリバースプロキシで終端する)。URL に認証情報やパスは書けない
- コールバックはイベントループのスレッドで呼ばれる。`start` / `subscribe` / `end` はどのスレッドからでも呼べ、コールバックの中から `end` してもよい。`end` の後はコールバックを外す
- ホスト名の解決 (getaddrinfo) はイベントループのスレッドで行い、その間ループが止まる (`connect_websocket` と同じ)。再接続のたびに解決する

## 外向きの通信・Redis・ログ

```cpp
#include "portus/net.hpp"     // どれも完了まで戻らない。ハンドラ (ワーカースレッド) から呼ぶ
JsonRequest req;
req.headers = { { "Authorization", "Bearer ..." } };
req.body = Json::object({ { "q", "x" } });
Json res = fetch_json("https://api.example.com/v1/items", req);

#include "portus/redis.hpp"
RedisClient redis("127.0.0.1", 6379);
redis.set("k", "v");

#include "portus/push.hpp"
send_notification(subscription, "{\"title\":\"通知\"}", { "mailto:admin@example.com", VAPID_PUBLIC, VAPID_PRIVATE });

#include "portus/aws.hpp"
put_object("ap-northeast-1", "my-bucket", "logs/a.txt", "body");   // 認証: 環境変数 → ~/.aws/credentials → IMDSv2
```

- `fetch` はリダイレクトに従わない (`return_redirects` で 3xx の頭だけを受け取り、転送先は呼び出し側で確かめる)、合計時間で打ち切る、応答は 16MiB まで、https は証明書の連鎖とホスト名を検証する (`ca_file` で CA を指定可)
- `HTTPS_PROXY` などのプロキシ設定は見ない。名前解決 (`getaddrinfo`) には個別のタイムアウトが無い
- `FetchRequest::cancel` / `JsonRequest::cancel` (`std::shared_ptr<const std::atomic<bool>>`) を別スレッドから立てると、接続・TLS・送受信の待ちから 20ms 以内に `FetchCancelled` (`FetchError` の派生) で戻る。名前解決の最中は止められない ([仕様](../spec/feature/net-cancel-ws-protocol.md))
- ログは `logger_from_env(scope)` (`LOG_LEVEL` / `LOG_FORMAT` / `LOG_DIR`)。書き込みは専用スレッドで行い、詰まったら溜め込まずに捨てて件数を残す
- Vestigium の置き場所 (`VESTIGIUM_LOGS_DIR` の `<code>/YYYY-MM-DD.jsonl`) へも書くには `LoggerOptions::vestigium_service_code` を指定する ([仕様](../spec/feature/vestigium-augur.md))
- ライブラリ初期化時に `SIGPIPE` を無視に設定する (POSIX)。切れた相手への書き込みをエラーとして受け取るため

## 計測

`examples/hello_server.cpp` と、同じルート・ミドルウェアを TypeScript 版で書いたものを比べた。
条件: Linux x86-64 (4 コア)、Node.js 22.23、gcc 13 `-O2`、ログは標準出力 (pretty)、負荷は同じ PC 上の Node 製クライアント (keep-alive 100 接続、`GET /health` と 1KB の `POST /echo` を交互)。

| | C++ (ワーカー 4) | C++ (`worker_threads = 0`) | Node (TypeScript 版) |
|---|---|---|---|
| 待機時の RSS | 5.8 MB | 5.8 MB | 62.4 MB |
| 8 万件処理後の RSS | 9.4 MB | 8.8 MB | 81.9 MB |
| 接続 1000 本を保持中の RSS | 10.0 MB | — | 87.5 MB |
| 応答時間 p50 / p99 | 3.0 ms / 14.4 ms | 4.0 ms / 14.0 ms | 3.6 ms / 13.4 ms |
| サーバの CPU 時間 (6 万件) | 2.7 秒 | 2.2 秒 | 2.3 秒 |

- メモリは約 1/9。CPU 時間と応答時間は Node 版と同程度 (この計測はクライアント側が上限になっており、サーバ単体の最大性能を測ったものではない)
- 1 回の計測値で、環境によって変わる。傾向の確認用
