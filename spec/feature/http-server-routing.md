# HTTP サーバーの照合・本文上限・応答の差し替え・正常停止

Aedilis の C++ 移行の段階 0 (Portus P2)。決定は Aedilis の `spec/feature/cpp-migration/stage0-portus.md` (D-1〜D-5)、不足の根拠は同 `lib-portus.md` §13 の G2・G3・G9・G10・G11・G12・G18・G21 と `runtime.md` §2・§10.2。

## 目的

Aedilis (Hono + `@hono/node-server`) の HTTP の振る舞いを Portus の `HttpServer` で再現するために、表駆動ルータとサーバーに選択式の部品を足す。既定値は従来の動作のままで、今の利用者 (Actio) は何も変えずに同じ結果になる。Portus の鉄則「表に無いものは 404」は変えない。未一致の要求は別のルートへ回さず、応答の形だけを差し替えられる。

## API

公開ヘッダは C++17 で読める形のまま (`std::optional` と `std::function` だけを使う)。

### パスの照合 (`RouterOptions`、`HttpServerOptions::routing`)

| 欄 | 既定 | 内容 |
|---|---|---|
| `strict_paths` | `false` | `true` で末尾スラッシュと空の区切りを区別する。`/a`・`/a/`・`//a` は別のパスで、`/api//x` は `/api/x` に一致しない (Hono の既定と同じ)。表のパスは `/` で始める (違えば `std::invalid_argument`)。`/` は空の区切り 1 つとして扱う。変数 (`{id}`) は空の区切りに一致しない |
| `head_uses_get` | `false` | `true` で `HEAD` を `GET` の行でも受ける。表の上から順に、`HEAD` か `GET` で最初に一致した行を使う。ハンドラの `ctx.method` は `HEAD` のまま。応答は `GET` と同じステータス・ヘッダ・`content-length` で、本文を送らない |

`Router(defs, RouterOptions)` で直接も使える。`HttpServer::set_routes` は `routing` と同じ設定で表を作る。

### 末尾ワイルドカード `{name:*}`

- 表の最後の区切りにだけ書ける。途中に書くと `std::invalid_argument`。
- 残りの区切りを **0 個以上** 受ける。接頭辞そのものにも空文字で一致する (`/files/{rest:*}` は `/files` に一致し、`rest` は `""`)。Hono の `/meeting/*` が `/meeting` に一致するのと同じ (`runtime.md` §2.6、`glab.md` §2.1)。
- 値は **復号せず**、受け取ったままの区切りを `/` で繋いだ文字列を `params[name]` (と `query[name]`) に入れる。`/files/a/b%20c` は `a/b%20c`。区切りごとの値が要るハンドラは、値を `/` で分けてから区切りごとに `percent_decode_strict` で復号する (`%2F` と `/` を区別できる)。
- 残りの中に復号すると `/` になる区切り (`%2F`) や不正な `%` 列・UTF-8 があっても一致する。Hono の末尾 `*` と同じで、`/api/integrations/glab/{rest:*}` の配下の要求はどれも表の行に一致し、`not_found` へ落ちない (GLab のゲートが 403 `unclassified_glab_operation` を返せる)。
- `{name:*}` より前の固定の区切りと変数は従来どおり復号してから比べ、復号できなければその行に一致させない。
- 既定の照合では空の区切りを捨てた後で繋ぐ。`strict_paths` では空の区切りも残す (`/files/a//b/` は `a//b/`)。
- `.` と `..` は正規化せずそのまま渡す。ファイルを返すハンドラは自分で検証する (静的配信は P3)。
- 表に書いた行として評価するので、フォールバックにはならない。型の分からない `{x:foo}` は従来どおりリテラル。

### ルートごとの本文上限 (`RouteDef`、`HttpServerOptions`)

| 欄 | 既定 | 内容 |
|---|---|---|
| `RouteDef::max_body_bytes` | なし | この経路の本文上限。ヘッダ部の `Content-Length` だけで判定し、本文を読む前に 413 を返す (受付判定の後)。無ければ `HttpServerOptions::max_body_bytes` |
| `RouteDef::body_too_large` | なし | この経路で上限を超えたときの応答 (`Reply(const RequestHead&)`)。無ければ `HttpServerOptions::body_too_large`、それも無ければ 413 `payload too large.` |
| `RouteDef::should_merge_body` | `true` | `false` でボディを `ctx.query` へ足さない (multipart など)。`ctx.body` はそのまま入る |
| `HttpServerOptions::max_body_bytes` | 1 MiB | 上限を書いていない経路と、表に無い要求の本文上限 (従来の全体の上限と同じ値・同じ扱い) |
| `HttpServerOptions::max_route_body_bytes` | なし (= `max_body_bytes`) | `RouteDef::max_body_bytes` に書ける最大値 |

- 既定の上限と、経路に書ける最大値を分けて持つ。大きな本文を受ける経路 (GPS の写真) だけを上げ、上限を書いていない経路 (GET を含む) は `max_body_bytes` のまま。全体の既定を 10 MiB に上げると、上限の無い全経路が接続ごとに 10 MiB を溜めうる (`max_connections` 1024 本で約 10 GiB。`lib-portus.md` G9)。
- 最大値を超える経路の上限は黙って切らず、`HttpServer` の生成と `set_routes` で `std::invalid_argument` (`set_routes` は前の表のまま)。`max_route_body_bytes` が `max_body_bytes` より小さいときも生成で `std::invalid_argument`。
- `POST`・`PUT`・`PATCH`・`DELETE` 以外 (GET・HEAD・OPTIONS) の本文はハンドラへ渡さない (`ctx.body` は従来どおり空)。上限の判定は同じで、本文は溜めずに読み捨ててからハンドラへ進む。

表の 1 行に書けるように `RouteDef::with_body_limit(bytes, too_large = {})` と `RouteDef::without_body_merge()` (自分を返す) を持つ。

```cpp
options.max_route_body_bytes = 10551296;	//経路に書ける最大値。上限を書かない経路は max_body_bytes (1 MiB) のまま
options.admit = admit_gps;	//requireAuth (401) → レート制限 (429)。GPS 以外の経路には std::nullopt
options.routes = {
	RouteDef("POST", "/api/checkin/gps", gps).with_body_limit(10551296, photo_invalid).without_body_merge(),
	RouteDef("POST", "/api/meetings/{id}/responses", respond).with_body_limit(131072, too_large_ja),
	{ "GET", "/api/health", health },
};
```

### 受付判定 (`HttpServerOptions::admit`)

`std::function<std::optional<Reply>(RequestContext&)>`。ルートが一致し、ヘッダ部まで読んだ時点 (本文は未受信) でイベントループのスレッドから呼ぶ。

一致した要求の判定順:

1. 受付判定 `admit` (認証・流量制限)。
2. 本文上限 (`Content-Length` を経路の上限と比べて 413)。
3. 本文を受け、ミドルウェアとハンドラへ進む。

Node の GPS チェックイン (`checkin.md` §2.3: `requireAuth` 401 → レート制限 429 → `bodyLimit` 413。レート制限は形式不正の要求も数える) と GLab のゲート (`glab.md` §2.2: 分類 403 → 委譲ヘッダ 401 → 本文の上限 413) は、この順で上限を超える要求も先に 401・403・429 になり、流量制限に数えられる。どちらも本文を 1 バイトも溜めないうちに決まるので、受ける量は増えない。会議・Managed Meet (`bodyLimit` が先) は、その経路の `admit` で `std::nullopt` を返し、続く検査をハンドラ側に置く (上限を超えた要求は 413 になり、ハンドラ側の流量制限に数えられない)。

- `Reply` を返すと、ハンドラへ進まずにその応答を返す。本文が残っていれば (`Content-Length` > 0) 読まずに `connection: close` で閉じる (本文の続きを次の要求と取り違えないため)。`Expect: 100-continue` には `100 Continue` を送らない。
- `std::nullopt` なら本文上限を判定してから本文を受け、ミドルウェアとハンドラへ進む。`ctx.state` に書いた値 (認証結果など) はハンドラまで引き継ぐ。`ctx.body` はまだ空。
- ブロックする処理を置かない (WebSocket の `authorize` と同じ制約)。PASETO の検証のように CPU だけで終わる判定と、流量制限の表引きを想定する。
- 例外は `admit failed` をエラーログに残し、内部エラーの応答 (下記) にする。
- 未一致の要求・CORS の preflight・WebSocket の切り替え要求には呼ばない。これらは従来どおり本文上限 (未一致は `max_body_bytes`) を先に見る。

### 応答の差し替え (`HeadReplyBuilder`)

`using HeadReplyBuilder = std::function<Reply(const RequestHead&)>;`

| 欄 | 既定 | 呼ばれる時点・スレッド |
|---|---|---|
| `not_found` | 404 `not found.` | 表に一致しない要求。イベントループ。ミドルウェアは通らない |
| `body_too_large` | 413 `payload too large.` | 全体またはルートの上限を超えた要求 (ルートの差し替えが優先)。イベントループ |
| `internal_error` | 500 `internal error.` | ハンドラ・受付判定の例外、ハンドラの応答ヘッダの不正。ワーカーとイベントループの両方から呼ばれるので状態を持たない関数にする |
| `server_busy` | 503 `server busy.` | 表に一致した要求で、ワーカー待ちが `max_pending` を超えたとき。イベントループ。ミドルウェアとハンドラは通らない |

- 差し替えが例外を投げたとき、または送れない見出し (名前が token でない・値に改行など) を入れたときは `reply builder failed` (`hook`・`err`) をエラーログに残し、**その差し替えの既定の応答** に戻す (`not_found` は 404 `not found.`、`body_too_large` は 413 `payload too large.`、`internal_error` は 500 `internal error.`、`server_busy` は 503 `server busy.`)。内部エラーの応答には替えない。
- ハンドラの応答の見出しが不正なときは `internal_error` の応答にする (上の検査を通った応答なので、その見出しは送れる)。
- `not_found` は応答の形を変えるだけで、別のルートを呼ばない (D-3)。Aedilis は `/api/` 始まりに `{"error":"not_found"}`、他に 404 の本文を返す。
- `server_busy` は、呼ぶ側が決まった形の JSON だけを読むサービスのためにある。`retry-after` も付けられる。応答の後も接続は続ける。停止中の WebSocket の切り替えを断る 503 (`server shutting down.`) には使わない。
- 未一致の要求の本文は溜めずに読み捨ててから応答し、接続を続ける (従来は全体の上限まで溜めてから 404 を返していた。応答と接続の扱いは同じ)。

### 要求の情報 (`RequestContext`)

| 欄 | 内容 |
|---|---|
| `target` | 要求行のターゲット (パス + クエリ) を受け取ったまま。GLAB の HMAC など署名の対象に使う |
| `query_first(key)` | クエリ文字列で `key` が最初に現れたときの値 (先勝ち)。`+` は空白、`%xx` は復号、不正な `%` 列はそのまま (`parse_query_string` と同じ復号)。無ければ `std::nullopt`。`ctx.query` は従来どおり後勝ちで、ボディとパス変数も混ざる |
| `disconnected` / `client_disconnected()` | 接続が閉じたときにイベントループのスレッドが立てる `std::atomic<bool>` (共有)。長い処理の途中で見て打ち切れる |

`first_query_value(target, key)` は同じ処理の自由関数。キーも復号してから比べる。

### 同名ヘッダの連結 (`Headers::combined`)

`std::optional<std::string> combined(std::string_view lower_name) const` は同名ヘッダを届いた順に `", "` で連結する (Fetch API の `Headers.get`)。無ければ `std::nullopt`。`get` / `find` は従来どおり最初の 1 つ。要求のヘッダ部は `max_header_bytes` 以内なので連結した長さもその範囲に収まる。

### CORS (`HttpServerOptions::cors`、`CorsOptions`)

| 欄 | 既定 | 内容 |
|---|---|---|
| `allow_origin` | `"*"` | 全応答の `Access-Control-Allow-Origin`。`"*"` 以外なら `Vary: Origin` も付ける |
| `allow_methods` | `GET HEAD PUT POST DELETE PATCH` | preflight の `Access-Control-Allow-Methods` (`,` で繋ぐ。Hono の既定) |
| `max_request_headers` | 100 | preflight で返す `Access-Control-Request-Headers` の要素数の上限 |

- 設定すると、ハンドラの応答・404・413・500・拒否 (400・411・421・431・403・503) を含む全応答に `access-control-allow-origin` を付ける。応答に既にあれば足さない。
- `OPTIONS` で、明示した `OPTIONS` の行が無く、パスが表のどれかの行 (メソッドを問わない) に一致するときは preflight として 204 を返す。本文・`content-length`・`content-type` は付けない。`Access-Control-Max-Age`・`Access-Control-Allow-Credentials`・`Access-Control-Expose-Headers` は付けない。
- 要求の `Access-Control-Request-Headers` (同名ヘッダは `combined` で連結) を `,` で分け、要素ごとに前後の空白を落として `,` で繋いだ値を `Access-Control-Allow-Headers` に入れ、`Vary: Access-Control-Request-Headers` (`allow_origin` が `"*"` 以外なら `Origin, Access-Control-Request-Headers`) を足す。要素数は Lorica の `input_budget` で数え、上限を超えたら返さない (preflight は通らない側に倒す)。
- 表に無いパスの `OPTIONS` は 404 (Node 版は全パスに 204。D-3 の意図した差分)。
- 認証の有無は見ない。受付判定 (`admit`) も preflight には呼ばない。
- 見出しとして送れない `allow_origin`・メソッドは `HttpServer` の生成時に `std::invalid_argument`。

### 相手の切断 (`HttpServerOptions::watch_client_close`)

- `false` (既定): ハンドラの実行中は従来どおり接続を読み止める。`disconnected` は接続のエラー・期限切れ・サーバーの停止 (`close` / `drain` の期限) で接続が閉じたときに立つ。
- `true`: 実行中も接続を読み続け、相手が閉じたら (FIN を含む) 接続を閉じて `disconnected` を立て、応答を捨てる。Node の http サーバー (`httpAllowHalfOpen` 既定) が FIN で要求を打ち切るのと同じ。実行中に続きの要求が届いたら 1 回分 (64KiB 以内) だけ取っておいて読み止める。そのため先読みがある接続では以後の切断を見ない。

### 待ち受けアドレス (`HttpServer::listen(port, host)`)

| `host` | 待ち受け |
|---|---|
| `"127.0.0.1"` (既定) | IPv4 のループバックだけ |
| `"0.0.0.0"` | 全 IPv4 アドレス |
| `"::"` | 全 IPv6 アドレスと全 IPv4 アドレス (デュアルスタック)。`IPV6_V6ONLY` を明示して外す (既定は Linux が 0、Windows が 1 で、OS によって違うため) |
| `"::1"` など | そのアドレスだけ |

- `"::"` で IPv4 から届いた接続の `ctx.remote_addr` は `::ffff:127.0.0.1` のような IPv4 射影の形になる (Node と同じ)。
- IPv6 が無い環境では `"::"` が `std::runtime_error` になる。そのときは `"0.0.0.0"` で待ち受け直す。
- Aedilis は `serve({ fetch, port })` (全アドレス) に合わせて `"::"` を渡す (`runtime.md` §2.9)。

### 正常停止 (`HttpServer::drain`)

`void drain(int timeout_ms, std::function<void()> on_drained = {})`

1. 待ち受けを閉じ、新しい接続を受けない。
2. 次の要求を待っているだけの keep-alive 接続はすぐ閉じる。WebSocket には 1001 `server shutting down` を送る。
3. 受信中・処理中・送信中の要求は応答まで進め、`connection: close` で送り切ってから閉じる (送り切った後、相手が閉じるまで最長 2 秒待つ)。受信中の要求が WebSocket の切り替え要求なら 503 `server shutting down.` で断る (1001 を送った後に増やさない)。
4. WebSocket は閉じる手順 (相手の close を受けて送信側を閉じ、相手が閉じる) が終わるまで待つ。相手が応じなければ WebSocket 自身の close 待ち (5 秒) で切る。WebSocket が閉じても `HttpServer` には知らせが来ないので、HTTP の接続が尽きた後は 50 ms ごとに残りを見る。
5. HTTP の接続と WebSocket が尽きたら、または `timeout_ms` を過ぎたら残りの接続と WebSocket をすぐ閉じ、`on_drained` をイベントループのスレッドで呼ぶ。期限で閉じた接続の応答は送らず、実行中のハンドラには `disconnected` が立つ。期限切れは `http drain timed out` (`open`・`websockets`) を警告ログに残す。

- どのスレッドからでも呼べる。2 回目以降は最初の期限のまま `on_drained` だけを足し、終わった後・`close` の後に呼ぶとすぐ知らせる。ループが動いていなければ呼び出したスレッドで `on_drained` を呼ぶ。
- ワーカープールの合流は `close` で行う。drain の後にも `close` を呼ぶ (イベントループのスレッドから呼ぶと、実行中のハンドラが終わるまでループが止まる)。

### 停止の合図 (`portus/stop_signal.hpp`、`StopSignal`)

```cpp
EventLoop loop;
HttpServer http(loop, std::move(options));
http.listen(port, "::");
StopSignal stop(loop, [&](StopReason reason) {
	log.info("stopping", Json::object({ { "reason", stop_reason_name(reason) } }));
	outbox.stop();
	http.drain(10000, [&] { loop.stop(); });
});
loop.run();
http.close();
log.flush();
```

- POSIX は `SIGINT` (`Interrupt`) と `SIGTERM` (`Terminate`)、Windows は `SetConsoleCtrlHandler` で `CTRL_C_EVENT` (`Interrupt`)・`CTRL_BREAK_EVENT` (`Break`)・`CTRL_CLOSE_EVENT` (`Close`)・`CTRL_LOGOFF_EVENT` (`Logoff`)・`CTRL_SHUTDOWN_EVENT` (`Shutdown`) を受ける。
- 最初の合図だけを `on_stop` へ渡し、イベントループのスレッドで呼ぶ。同じ合図の 2 回目は OS の既定の動作 (終了) に戻す (POSIX は `SA_RESETHAND`、Windows の Ctrl+C / Ctrl+Break は次のハンドラへ回す)。Node の `process.once` と同じ。
- POSIX のシグナルハンドラは、ロックの無い `std::atomic<int>` で実行中の数を数え、書き込み先を読み、非ブロッキングのソケット対へ 1 バイト `write` するだけ (非同期シグナル安全)。ループがそれを読んで `on_stop` を積む。破棄では `sigaction` を戻して書き込み先を外した後、実行中のハンドラが抜けるのを待ってからソケット対を閉じる (`sigaction` は他のスレッドで実行中のハンドラを待たないため。待たずに閉じると、使い回された番号へ書きうる)。
- Windows の閉じる・ログオフ・シャットダウンは、制御ハンドラが戻るとプロセスが終わる。`StopSignal` を破棄するまで (最長 `hold_ms`、既定 5000) 制御ハンドラを戻さずに待つので、停止の手順を終えてから破棄する。OS 側の待ち時間 (閉じるは約 5 秒) を超えると OS がプロセスを終わらせる。
- `CREATE_NEW_PROCESS_GROUP` で起動されたプロセスは Ctrl+C が無効になっている (OS の仕様)。外から止めるときは `CTRL_BREAK_EVENT` を送る。Excubitor が HQ でどの合図を送るかは Aedilis の段階 9b の前に確かめる。
- `request_stop(reason)` でプログラムから同じ手順を始められる (どのスレッドからでも)。`stop_requested()` で合図の有無を読める。
- プロセスに 1 つだけ作れる (2 つ目は `std::logic_error`)。破棄すると元のハンドラに戻し、まだ呼んでいない `on_stop` は呼ばない。`EventLoop` より先に破棄する。
- ループのスレッド以外から破棄すると、ループで実行中の `on_stop` が終わるまで戻らない (全プラットフォーム。ループの後ろに空の処理を積んで待つ)。`on_stop` が参照で掴んだ値を、破棄の直後に壊してよい。ループのスレッド (`on_stop` の中を含む) から破棄したとき、止まったループのときはその場で戻る。

## 上限と外部入力

| 入力 | 上限・扱い |
|---|---|
| 本文 | `Content-Length` をヘッダ部の段階で経路の上限 (無ければ `max_body_bytes`) と比べる。経路の上限は `max_route_body_bytes` 以下 (生成・`set_routes` で検査)。超えたら本文を 1 バイトも溜めずに 413 を返して閉じる |
| 本文を渡さないメソッド (GET・HEAD・OPTIONS) の本文 | 上限の判定は同じ。溜めずに読み捨てる |
| 未一致の要求の本文 | `max_body_bytes` まで。溜めずに読み捨てる |
| 受付判定で断った要求の本文 | 読まずに閉じる |
| `Access-Control-Request-Headers` | ヘッダ部の上限 (16KiB) の内側。要素数を `input_budget` で `max_request_headers` まで |
| `{name:*}` の連結 | ヘッダ部の上限の内側。長さを Lorica の `checked_add` で数えてから確保する |
| drain 中の WebSocket | 新しい切り替えは 503。残りは `timeout_ms` (と WebSocket の close 待ち 5 秒) で閉じる |
| 実行中に届いた続きの要求 (`watch_client_close`) | 1 回の読み取り (64KiB) で読み止める |
| drain | `timeout_ms` で残りを閉じる |

## 従来の動作との差

既定値のままなら、次の点を除いて従来と同じ応答になる。既存のテストの期待値は変えていない。

- ルートが一致した要求の 413 のアクセスログの `handler` が、`-` からそのルートのハンドラ名になった。
- `listen(port, "::")` が Windows でも IPv4 を受ける (`IPV6_V6ONLY` を外す)。Linux の多くの環境では従来から同じ動作。
- GET など本文を渡さないメソッドの本文と、表に無い要求の本文は、溜めずに読み捨てる (`ctx.body` が空なこと・応答・keep-alive は同じ)。

## 呼び出し元 (Aedilis)

| 部品 | 段階 | 使い方 |
|---|---|---|
| `strict_paths`・`head_uses_get` | 1 | `runtime.md` §2.2 の経路の厳密一致と HEAD |
| `{name:*}` | 1・8 | 会議ページの `/meeting/*` へのヘッダ付与、GLab の名前空間 (`/api/integrations/glab/...` を 403 で受ける) |
| `not_found`・`internal_error` | 1 | `/api/` の `{"error":"not_found"}`、既定エラー処理 (`runtime.md` §2.8) |
| `cors` | 1 | `cors({ origin: '*', allowMethods: [...] })` (`runtime.md` §2.3) |
| `listen(port, "::")` | 1 | 全アドレスでの待ち受け (`runtime.md` §2.9) |
| `drain`・`StopSignal` | 1・9b | `SIGTERM`/`SIGINT` と Windows のコンソール制御からの停止手順 (`runtime.md` §2.10) |
| `target`・`query_first` | 3・8 | GLAB の HMAC、会議ページのクエリ `meeting` (先勝ち) |
| `max_body_bytes`・`max_route_body_bytes`・`body_too_large`・`admit`・`without_body_merge` | 5〜8 | GPS (`max_route_body_bytes` 10,551,296・`photo_invalid`)、会議 (131,072・`入力が大きすぎます`)、Managed Meet (8,192)、GLAB 委譲 (64KiB)。GPS と GLab は認証・分類・流量制限を本文上限より前に行う |
| `client_disconnected` (`watch_client_close`) | 7・8 | GLAB 委譲・Managed Meet の `c.req.raw.signal` |
| `Headers::combined` | 8 | GLAB 委譲の `headers.get(name)` を使うダイジェスト |

## テスト

`cpp/tests/` に追加し、`portus_tests` に登録した。実行は人間の許可を得てから行う (この変更ではビルドまで確認)。

- `http_routing_test.cpp`: strict の区別 (末尾スラッシュ・空の区切り・`/`・変数と空の区切り)、既定の動作の維持、HEAD を GET の行で受ける順序、`{name:*}` (空の残り・受け取ったままの値・`%2F` と不正な `%` 列を残りでは受ける・固定の区切りと変数は復号して比べる・GLab の名前空間・途中に置いたときの例外・strict)、`has_path`、`RouteDef` の補助、`first_query_value` の先勝ちと復号、`Headers::combined`
- `server_options_test.cpp`: 実ソケットで strict と HEAD (`content-length` と本文なし)、`target` と `query_first`、ルートごとの本文上限 (本文を送らずに大きな `Content-Length` だけ送ってもすぐ 413、ルートとサーバーの差し替え、上限の無いルートは `max_body_bytes`)、経路に書ける最大値 (`max_route_body_bytes` まで上げた経路だけが大きな本文を受ける、GET・未一致は既定の上限、GET の本文を読み捨てて次の要求へ進む、最大値を超える経路・最大値が既定より小さい設定の例外、`set_routes` の例外で前の表のまま)、受付判定 (本文前の 401 と接続の close、`ctx.state` の引き継ぎ、例外の 500、未一致には呼ばない)、受付判定と本文上限の順 (上限を超える資格なしの要求が 401、上限を超える要求も流量制限に数えて 429)、`without_body_merge`、`not_found` (ミドルウェアを通らない、本文を読み捨てて接続を続ける)、`internal_error` (壊れた差し替えは既定に戻す)、差し替えの見出しの不正 (`not_found` は 404・`body_too_large` は 413 の既定に戻す)、`server_busy` (JSON と `retry-after`、CORS の見出し、ミドルウェアとハンドラを通らない、接続を続ける、壊れた差し替えは 503 の既定に戻す)、CORS (全応答の `Allow-Origin`、preflight の見出し、要素数の上限、表に無いパスの 404、`OPTIONS` の行の優先、固定 Origin の `Vary`、不正な設定)、`watch_client_close` の切断、既定でのサーバー停止時の切断の印、`"0.0.0.0"` と `"::"` (IPv6 が無ければ飛ばす)
- `server_drain_test.cpp`: 待機中の接続をすぐ閉じる、新しい接続を受けない、処理中の応答を `connection: close` で送り切る、期限で残りを閉じて応答を送らない、2 回目・`close` 後の drain、WebSocket に 1001 を送り閉じる手順が終わるまで終えない、close に応じない WebSocket を期限で閉じる、drain 中の切り替え要求の 503
- `stop_signal_test.cpp`: `request_stop` を 1 回だけループスレッドで渡す、2 つ目の生成の例外、破棄後に積まれていた `on_stop` を呼ばない、別スレッドからの破棄が実行中の `on_stop` を待つ、POSIX の `SIGTERM` と破棄後のハンドラの復元
- POSIX のシグナルハンドラと破棄が競合する場合 (他のスレッドで実行中のハンドラ) は、決まった順で起こせないためテストを置いていない。順序の根拠は上の「停止の合図」に記す。
