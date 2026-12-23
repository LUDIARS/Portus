# 外向き通信の取り消しと WebSocket クライアントの設定

Aedilis の C++ 移行の段階 0 (P7 外向き通信)。根拠は Aedilis の `spec/feature/cpp-migration/stage0-portus.md` の P7、`lib-portus.md` §13 の G12 (外向き) と G13、`auth.md` §4.3・§10.2、`meetings-session.md` §4.2、`meet.md` §4.1、`glab.md` の Composite の項。

## 目的

- `fetch` / `fetch_json` の実行中の呼び出しを、別のスレッドから打ち切れるようにする。Node 版は `AbortSignal` で、停止時の Composite の `dispose()` と、Managed Meet の要求の切断で通信を中断している。印が無いと、停止は各呼び出しの `timeout_ms` (10〜15 秒) を待つことになる。
- `connect_websocket` に、サブプロトコル (`Sec-WebSocket-Protocol`)・追加の要求ヘッダ・接続の期限・受信の上限を渡せるようにする。Cernere の `/ws/project` は `Sec-WebSocket-Protocol: bearer, <project JWT>` で認証し、`bearer` を選んで返す。

## fetch の取り消し (`portus/net.hpp`)

```cpp
using FetchCancelFlag = std::shared_ptr<const std::atomic<bool>>;
constexpr int kFetchCancelCheckMs = 20;

struct FetchRequest { /* 既存の欄 */ FetchCancelFlag cancel; };
struct JsonRequest  { /* 既存の欄 */ FetchCancelFlag cancel; };	//fetch へそのまま渡す

class FetchCancelled : public FetchError { public: FetchCancelled(); };	//what() は "cancelled"
```

使い方:

```cpp
auto stop = std::make_shared<std::atomic<bool>>(false);	//Composite などの持ち主が 1 つ持つ
portus::JsonRequest req;
req.timeout_ms = 15000;
req.cancel = stop;	//shared_ptr<atomic<bool>> は shared_ptr<const atomic<bool>> に変換できる
//ワーカースレッドで
portus::fetch_json(url, req);	//dispose で stop->store(true) すると FetchCancelled
```

振る舞い:

- 印が null なら従来と同じ (`timeout_ms` だけで打ち切る。待ちも区切らない)。例外は POSIX の `EINTR` で、従来はその場で `timeout` にしていたが、残り時間で待ち直す。
- 印があると、接続・TLS ハンドシェイク・送信・受信の待ちを `kFetchCancelCheckMs` (20 ms) に区切り、区切りごとに印を見る。立っていれば `FetchCancelled` を投げる。待たずに読み書きが進む間も、読み書きの 1 回ごとに印を見る。
- 呼び出しの始めに印が立っていれば、接続せずに `FetchCancelled`。URL・メソッド・ヘッダの誤り (`std::invalid_argument`) は印より先に知らせる。
- 1 つの印を複数の呼び出し・スレッドで共有してよい (停止時にまとめて打ち切る)。印は立てたら戻さない前提とする (途中で戻した場合、進行中の呼び出しが既に打ち切られたかどうかは保証しない)。
- 取り消しで抜けるときは、作りかけのソケット・TLS セッションを閉じる (`Channel` の破棄と同じ経路)。
- `timeout_ms` の扱いは変えない。期限切れは従来どおり `FetchError("timeout")`、接続の期限切れは `FetchError("cannot connect to <host>:<port>")`。
- 待ち直すのは、区切りが尽きたときとシグナルで早く戻ったとき (`EINTR`) だけ。`poll` / `WSAPoll` 自体の失敗 (`WSAENETDOWN`・`WSAENOBUFS`・`ENOMEM` など) は待ち直さず、印の有無にかかわらず従来どおりその場で失敗にする (送受信と TLS の待ちは `FetchError("timeout")`、接続の待ちはその候補をあきらめて次の候補へ)。失敗を「区切りが尽きた」と読んで期限まで CPU を回し続けることはない。区別は `src/core/socket_wait.hpp` の `wait_socket_status` (内部専用。公開の `wait_socket` は従来どおり両方を 0 で返す) で行う。

制限:

- 名前解決 (`getaddrinfo`) の最中は止められない。解決が終わってから印に気付く (従来から名前解決には個別の期限が無い)。
- 取り消しの反応は最大 `kFetchCancelCheckMs` 遅れる。印のある呼び出しは、待ちの間 20 ms ごとに起きる。
- 応答の本文を読み終えた後の解析 (`fetch_json` の JSON 解析) は取り消さない。

エラー:

| 状況 | 例外 |
|---|---|
| 印が立った (開始前・接続中・TLS・送受信中) | `FetchCancelled` (`FetchError` の派生、`what()` は `cancelled`) |
| 期限切れ | `FetchError("timeout")` (従来どおり) |
| `poll` 自体の失敗 (送受信・TLS の待ち) | `FetchError("timeout")` をその場で (従来どおり。待ち直さない) |
| 引数の誤り | `std::invalid_argument` (従来どおり。印より先) |

あわせて、chunked 応答の長さの和を Lorica の `checked_add` で求める。32 ビットの `size_t` で和があふれる入力も `response too large` にする (64 ビットでは従来と同じ)。

実装は `src/net/cancel_wait.{hpp,cpp}` (期限と印で区切る待ちと接続)、`src/core/socket_wait.hpp` と `src/core/socket.cpp` (`poll` の失敗と期限切れを分けて返す待ち)、`src/net/channel.cpp` (接続・TLS・読み書きの各所で使う)。

## WebSocket クライアントの設定 (`portus/ws.hpp`)

```cpp
constexpr int kDefaultConnectTimeoutMs = 10000;
constexpr std::size_t kMaxClientHandshakeBytes = 16 * 1024;

struct WebSocketClientOptions {
	std::size_t max_payload = kDefaultMaxPayload;	//1MiB。1 以上。超過は 1009 で切断
	int connect_timeout_ms = kDefaultConnectTimeoutMs;
	std::vector<std::string> protocols;	//Sec-WebSocket-Protocol
	HeaderList headers;					//追加の要求ヘッダ
};

std::shared_ptr<WebSocket> connect_websocket(EventLoop& loop, const std::string& url, const WebSocketClientOptions& options);
//既存の connect_websocket(loop, url, max_payload) は max_payload だけを設定した options で上のものを呼ぶ
```

既定の設定で呼ぶときは `connect_websocket(loop, url, WebSocketClientOptions{})` と型を書く。`connect_websocket(loop, url, {})` は C++ の多重定義の解決で `std::size_t max_payload` 版が選ばれ (空の `{}` から整数への変換は恒等変換、集成体 `WebSocketClientOptions` への変換はユーザ定義変換で、前者が勝つ)、`max_payload = 0` になる。0 は下の検証で `std::invalid_argument` にするので、黙って壊れた接続 (空でないメッセージがすべて 1009) にはならない。

Cernere の project WS (Aedilis 段階 3):

```cpp
portus::WebSocketClientOptions options;
options.protocols = { "bearer", access_token };	//ログイン応答の accessToken
auto ws = portus::connect_websocket(loop, to_project_ws_url(base), options);
```

送る要求 (この順。設定なしなら従来とバイト単位で同じ):

```
GET <target> HTTP/1.1
Host / Connection: Upgrade / Upgrade: websocket / Sec-WebSocket-Version: 13 / Sec-WebSocket-Key
Sec-WebSocket-Protocol: <protocols を ", " で連ねたもの>	(protocols が空なら送らない)
<headers を指定順に>
```

設定の検証 (`connect_websocket` の中で、接続を始める前。不正なら `std::invalid_argument`):

- URL は `ws://` と `wss://`。`wss://` は証明書と接続先の名前を検証する。CA は OS のものか `ca_file` (Aedilis は loopback の `http://` の Cernere を使う前提)。
- `connect_timeout_ms` は 1 以上。
- `max_payload` は 1 以上 (`std::size_t` 版の `connect_websocket` にも同じ検証が掛かる)。
- `protocols` の各要素は RFC 6455 の token (英数と `!#$%&'*+-.^_`|~` の 1 文字以上)。空・空白・`,`・制御文字・非 ASCII・重複は不可。重複は大文字小文字を区別せずに比べる (`bearer` と `Bearer` も不可。Node の `WebSocket` (undici) のコンストラクタが `SyntaxError` を投げるのと同じ)。JWT (base64url と `.`) は token に収まる。
- `headers` の名前は token、値は制御文字 (CR・LF を含む。タブは可) なし。`Host`・`Connection`・`Upgrade`・`Content-Length`・`Transfer-Encoding`・`Sec-WebSocket-*` は接続処理が決めるので指定できない (大文字小文字を区別せずに判定)。
- 要求のヘッダ部全体が `kMaxClientHandshakeBytes` (16KiB) を超える設定は不可。書き足す前に Lorica の `input_budget` から長さを引き、上限を超える文字列は作らない。Node・Portus のサーバもヘッダ部 16KiB 超は受けない。
- 例外の文には、サブプロトコルとヘッダの値を入れない (JWT などの秘密を含みうるため)。予約済みのヘッダ名だけは文に入れる。

応答の検証 (従来の `101` と `Sec-WebSocket-Accept` に加えて):

- `protocols` を提示したときは、応答に `Sec-WebSocket-Protocol` が 1 つだけあり、その値が提示した中の 1 つと完全一致 (大文字小文字を区別) する場合だけ接続する。
- 提示したのに応答に見出しが無い・値が空の場合は失敗する。WHATWG の WebSocket の手順 (Node 22 のグローバル `WebSocket` = undici の `Server did not respond with sent protocols.`) と同じで、設計 (`lib-portus.md` §13 G13 の「応答の `Sec-WebSocket-Protocol` が送ったものの 1 つであることを確かめる」) どおり。RFC 6455 4.1 は見出しの無い応答を許すが、Cernere の `bearer` は認証を兼ねるので、相手 (または間のプロキシ) が受けたと確かめられない接続を開いて `module_request` を送らない。
- 何も提示していなければ、応答に見出しが無いときだけ接続する。
- 提示していない値・複数の見出し・`,` で並べた値・何も提示していないのに返された場合も、`on_error("invalid Sec-WebSocket-Protocol")` と `on_close(1006)` で失敗する。相手の値は文に入れない。
- 応答のヘッダ部の上限は従来どおり 16KiB (`kMaxClientHandshakeBytes`)。
- 選ばれたサブプロトコルを取り出す口は持たない (Aedilis は使わない)。

時間と上限:

- `connect_timeout_ms` は、名前解決の後の接続開始から `101` を受け取るまで。過ぎたら `on_error("connect timeout")` と `on_close(1006)`。
- `max_payload` は受信メッセージ (分割の合計を含む) の上限。超えたら 1009 の close を送って切る。
- 受信は 1 フレームずつ解析して渡す (`FrameParser::append` / `next`)。1 回の読み込みに完全なメッセージと、その後ろの上限超過・不正なフレームが一緒に入っていても、前のメッセージを先に `on_message` へ渡してから切る (Node の `ws` / undici と同じ順序)。従来は同じ読み込みの中の前のメッセージも捨てていた。WebSocket のサーバ側 (`WebSocketServer`・HTTP との共有待ち受け) も同じ `WebSocket` を使うので同じ扱いになる。
- 送信待ちの上限 (16MiB) と、名前解決をループスレッドで行うことは従来どおり。

実装は `src/ws/client_handshake.{hpp,cpp}` (設定の検証と要求の組み立て、応答の検証) と `src/ws/client.cpp` (接続の進行)。

## 既存の呼び出し側への影響

- `fetch` / `fetch_json`: 印を設定しない呼び出しの動作は変わらない。`Channel` の接続は `connect_tcp` と同じ順序と失敗の扱いを `cancel_wait.cpp` で行う。
- `connect_websocket(loop, url, max_payload)`: 送る要求は従来とバイト単位で同じ。ただし、要求のヘッダ部が 16KiB を超える URL (パスとクエリが 16KiB 近い) は接続前に `std::invalid_argument` になる (従来は送ってサーバが拒否していた)。応答が `Sec-WebSocket-Protocol` を返した場合は、提示していないので失敗になる (RFC 6455 4.1 の必須事項)。`max_payload = 0` は接続前に `std::invalid_argument` になる (従来は接続し、空でないメッセージをすべて 1009 で切っていた)。
- WebSocket の受信 (クライアント・サーバとも): 1 回の読み込みで、不正・上限超過のフレームより前に揃っていたメッセージを捨てずに届ける。切断のコードと `on_error` の文は従来と同じ。`FrameParser::push` の振る舞いは変えていない (`append` / `next` を足しただけ)。
- fetch の待ち: `poll` の失敗は従来どおりその場で失敗にする (印付きの呼び出しでも空回りしない)。POSIX の `EINTR` だけは待ち直す。

## 呼び出し元 (Aedilis)

| 段階 | 呼び出し | 使う部品 |
|---|---|---|
| 3 | `CernereProjectClient` の `/ws/project` 接続 (`bearer, <project JWT>`、ping への pong、`module_request`) | `WebSocketClientOptions::protocols`、`connect_timeout_ms` |
| 6 | 会議の Composite (Cernere `/api/auth/exchange`・`/api/auth/service/*`) の `dispose()` による中断 | `JsonRequest::cancel` |
| 7 | Managed Meet の Google 呼び出しを、要求の切断 (`MeetOperation` の signal) で中断 | `JsonRequest::cancel` (段階 0 P2 の切断の印をそのまま渡す) |
| 8 | GLab 委譲の Composite の `dispose()` | `JsonRequest::cancel` |
| 9b | 正常停止で、進行中の外向き呼び出しを待たずに打ち切る | 停止用の印を共有 |

ping/pong・`module_request` の保留表と 10 秒の期限・5 秒後の再接続は Aedilis 側の部品に置く (Portus には置かない)。

## テスト

`cpp/tests/net_test.cpp` (fetch):

- `fetch_cancel_waiting_head`: 応答の頭を待つ間に 150 ms 後に印を立てると、期限 10 秒を待たずに `FetchCancelled` (`cancelled`) で戻る。
- `fetch_cancel_reading_body`: 本文の途中で止まった応答も打ち切れる。
- `fetch_cancel_tls_handshake`: TLS を話さない相手への https で、ハンドシェイクの待ちを打ち切れる。
- `fetch_cancel_before_start`: 開始前に立っていれば接続しない。`fetch_json` も印を渡す。引数の誤りは印より先。
- `fetch_cancel_unset_keeps_behavior`: 印が立たなければ通常の応答を受け取り、`timeout_ms` でも従来どおり `timeout`。
- `fetch_cancel_shared_flag`: 1 つの印で 2 本の進行中の呼び出しを打ち切る。

`cpp/tests/ws_client_test.cpp` (WebSocket クライアント。101 を手で返すサーバで Cernere を再現):

- `ws_client_cernere_subprotocol`: `bearer, <JWT>` と追加ヘッダを送り、サーバが選んだ `bearer` で開き、`{"type":"ping","ts":123456}` に `{"type":"pong","ts":123456}` を返す。
- `ws_client_default_request`: 設定なしの要求が従来の見出しだけであること。
- `ws_client_no_subprotocol_selected`: 提示したのに応答に見出しが無い・値が空なら、開かずに `invalid Sec-WebSocket-Protocol` と 1006。
- `ws_client_subprotocol_rejected`: 提示していない値・大小の違い・並べた値・複数の見出し・頼んでいない選択は error と 1006。
- `ws_client_invalid_options`: 不正なサブプロトコル (大文字小文字だけ違う重複を含む)・ヘッダ・予約済みのヘッダ名・期限・`max_payload = 0` (`connect_websocket(loop, url, {})` と `std::size_t` 版の 0 を含む)・上限超過・`wss://` は接続前に `std::invalid_argument`。
- `ws_client_large_header_within_limit`: 上限の内側の追加ヘッダはそのまま送る。
- `ws_client_connect_timeout`: 101 が来なければ `connect timeout` と 1006。
- `ws_client_max_payload`: 上限ちょうどは受け、超えたら 1009 の close を送って切る。テストのサーバは 2 つのフレームを 101 と一緒に 1 回で送るので、前のメッセージを捨てずに届けることも確かめる。
- `ws_client_message_before_protocol_error`: 完全なメッセージの直後に RSV の立った不正なフレームが同じ送信で届いても、メッセージを届けてから 1002 で切る。

`cpp/tests/ws_test.cpp`:

- `ws_frame_next_before_error`: `FrameParser::append` / `next` で、上限超過のフレームの前に揃ったフレームを先に取り出せ、上限超過は次の `next` で 1009 の `ProtocolError`。分けて足したフレームは揃うまで `false`。

`cpp/tests/net_test.cpp` (Windows だけ):

- `fetch_wait_poll_failure`: 有効なソケットの無い `WSAPoll` (失敗する) で、`wait_socket_status` が「区切りが尽きた」を返さず、`wait_socket_until` が印の有無とも期限 (3 秒) を待たずに 1 秒未満で戻る (失敗は `timeout`)。POSIX の `poll` は負の fd を無視して待つだけで失敗を作れないため、Windows だけで確かめる。

ビルドは MSVC (Visual Studio 2026、x64、Release、`/W4`) で警告なしを確認した。テストの実行 (CTest・ASan + UBSan・TSan) は人間の許可を得てから行う。
