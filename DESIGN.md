# Portus 設計

## 0. 目的

Node サーバが抱える脆弱性の大半は、自分のコードではなく **巨大な依存ツリー** から来る。
Portus は、サーバで実際に使う機能だけを小さく自作して依存ツリーを切り、
「何が到達可能で、何がログに出て、どこへ通信するか」をコードを読めば分かる状態にする。

参照元は vtn-team/VTN-Connect の NodeJSServer。棚卸しの結果は `docs/dependency-audit.md`。

## 1. 決め事

### 1.1 実行時依存はゼロ

- `dependencies` を持たない。開発依存は `typescript` と `@types/node` だけ (バージョン完全固定)
- 新しい依存を足すときは、`docs/dependency-audit.md` に過去の脆弱性と代替案を書いてから

### 1.2 暗号・圧縮のプリミティブは自作しない

- AES-GCM / ECDH / HKDF / ECDSA / SHA-2 / HMAC / 乱数は `node:crypto` (OpenSSL) を使う
- 自作するのは、その上の **プロトコル組み立て** (RFC 8291 の鍵導出手順、VAPID の JWT、AWS SigV4) だけ
- 圧縮が必要になったら `node:zlib` を使う
- 暗号プリミティブを自作すると、タイミング差やパディングの扱いで新しい脆弱性を作るため採らない

### 1.3 使う機能だけを作る

- 汎用ライブラリの網羅性 (拡張・プロキシ・リトライ・全 API の型) は持たない
- 「あると便利」ではなく「呼ばれている」ものだけを足す。足すときはテストを一緒に

### 1.4 透明なルーティング

- ルートは 1 行 1 ルートの表。上から評価して最初の一致を使う
- 親ルートへのフォールバック・型不一致時の別ルート流入はしない
- `"モジュール#関数"` は `[A-Za-z0-9_]` だけを許し、表に載ったモジュールしか読み込まない (任意ファイルの読み込みを防ぐ)
- `router.list()` で表をそのまま公開できる

### 1.5 安全側の既定値

| 項目 | 既定 |
|---|---|
| HTTP 待ち受け | `127.0.0.1` (前段のリバースプロキシ経由を想定) |
| HTTP ボディ | 1MiB、超過 413 |
| WebSocket ペイロード | 1MiB、超過は 1009 で切断。マスク無し・RSV・不正 UTF-8 は切断 |
| 外部 fetch | リダイレクト禁止、タイムアウト付き、エラー本文は 500 文字で切る |
| Web Push 送信先 | https の既知 push サービスのみ |
| 外部入力のオブジェクト化 | null プロトタイプ + `__proto__` / `constructor` / `prototype` を捨てる |
| ログ | 秘匿キーをマスク。HTTP アクセスログにボディ・クエリを出さない |

### 1.6 ホットリロードは開発専用

- ESM はモジュールキャッシュを消せないため、`import("file?v=N")` で別モジュールとして読み直す。古い版はメモリに残る
- 差し替えるのは状態を持たない層 (ハンドラ・ルート表) だけ。状態を持つ層は `portus-dev` が再起動する
- 壊れたルート表は採用せず、前の表で動き続ける

## 2. 構成

```
src/
  http/   types (契約) / router / body / reply / middleware / handlerResolver / server
  ws/     frame / handshake / socket / server / client
  push/   encrypt (RFC 8291) / vapid (RFC 8292) / endpoint (送信先の許可) / send
  aws/    sigv4 / credentials / s3
  redis/  resp / client
  ai/     openai / anthropic / gemini / notion
  net/    fetchJson
  log/    level / record (マスク) / format / sink / logger / consoleBridge / process
  hot/    versionedImport / handlerRegistry / routeReloader / watcher
  env.ts / id.ts / safeObject.ts
bin/portus-dev.js   tsc --watch + 再起動 / ホットスワップの振り分け
```

各ファイルは 1 つの責任だけを持つ (LUDIARS コード規約の SRP)。

## 3. 検証

- 仕様の検証値と突き合わせる: RFC 6455 (Sec-WebSocket-Accept)、RFC 8291 Appendix A (Web Push 暗号文)、AWS ドキュメントの SigV4 署名例
- HTTP / WebSocket は実ソケットで往復させる (ループバック、空きポート)
- 外部サービス (S3 / Redis / 各 AI API / push サービス) への実通信はテストに含めない

## 4. C++ 版 (`cpp/`)

HTTP と WebSocket を同じポートで受ける構成は [C++ の HTTP・WebSocket 共有待ち受け](spec/feature/shared-http-websocket.md) に定める。

§0〜§1 の決め事はそのまま引き継ぐ。違いと追加だけを書く。使い方は `cpp/README.md`、TypeScript 版から変えた点は `docs/cpp-review.md`。

### 4.1 なぜ作るか

- Node のサービスは 1 つごとに V8 を抱える (待機時 約 60MB)。常駐するローカルサービスが増えるとそのまま積み上がる
- npm で入れるサービスは、インストールのたびに依存ツリーを取り込む。C++ 版はビルド時に何も取得しない

### 4.2 依存

- 外部依存は **OpenSSL (libcrypto / libssl) だけ**。OS / パッケージマネージャが配るものを使い、リポジトリに同梱も取得もしない
- 例外は任意ターゲット `portus::postgres` の libpq (PostgreSQL の配布物)。libpq があるときだけ作り (`PORTUS_WITH_POSTGRES`)、`portus` 本体は依存しない。PostgreSQL のプロトコルと認証は自作しない ([PostgreSQL 接続層](spec/feature/postgres.md))
- §1.2 と同じく、暗号のプリミティブは自作しない。`crypto.cpp` は OpenSSL を呼ぶだけ
- JSON・HTTP・WebSocket・RESP の解析は自作する (プロトコルの組み立てに当たる)。テストの枠も自前で、テスト用ライブラリを足さない

### 4.3 実行モデル

- 入出力は `poll` を使う単一スレッドのイベントループ。接続の状態はこのスレッドだけが触る (ロックを持たない)
- HTTP のハンドラはワーカースレッドで動かし、結果をループへ戻す。ハンドラはブロックしてよい。`worker_threads = 0` でループ上の直接実行に切り替えられる (静的配信のようにディスクを同期で読むハンドラを載せる構成では 0 にしない)
- WebSocket のコールバックはループスレッドで呼ぶ。送信系はどのスレッドからでも呼べる (内部でループへ渡す)
- Redis / fetch / S3 / Push / PostgreSQL (`portus::postgres` の `acquire`・文・トランザクション・`close`・プールの破棄) は完了まで戻らない呼び出し。ワーカースレッドから使い、イベントループのスレッド (`worker_threads = 0` のハンドラを含む) からは呼ばない
- ログは専用スレッドで書く
- `epoll` / `io_uring` / IOCP などは使わない。ローカルサービスの接続数では `poll` で足り、Linux と Windows で同じコードになる

### 4.4 メモリに上限を置く

外から来る入力で伸びるものには、すべて上限を持たせる。

| 対象 | 上限 (既定) | 超えたとき |
|---|---|---|
| HTTP ヘッダ / ボディ | 16KiB / 1MiB | 431 / 413 |
| HTTP 同時接続 / ワーカー待ち | 1024 / 1024 | 接続を閉じる / 503 |
| WebSocket メッセージ / 送信待ち | 1MiB / 16MiB | 1009 / 切断 |
| ログの待ち行列 | 8192 件 | 捨てて件数を残す |
| fetch の応答 | 16MiB | 失敗 |
| RESP の bulk / 配列 / 入れ子 | 64MiB / 100 万 / 32 | 接続を捨てる |
| MQTT パケット | 1MiB | 接続を捨てて再接続 |
| JSON の入れ子 | 64 | 解析失敗 |
| DB の結果 (行 / 列 / 値 / 列名 / 合計) | 1024 / 128 / 1MiB / 1KiB / 16MiB | 失敗 (PostgreSQL は読み途中の接続を捨てる) |
| PostgreSQL の物理接続と接続の試行 | `PostgresPolicy::capacity` (最大 256) | 期限まで待って `DbTimeout` |
| multipart の部分数 / 部分のヘッダ部 / 文字欄 / ファイル | 16 / 8KiB / 64KiB / 1MiB (呼び出し側が変える) | 解析失敗 (`input_budget` にも確保前に計上) |
| 静的配信のファイル | 既定なし (呼び出し側が配る中で最大のファイルに合わせて必ず指定) | 起動時は例外、要求時は 404。1 要求でファイル全体を読み (HEAD・Range も)、応答は接続ごとの上限が無い送信待ちに写るので、最悪は `max_connections` × `max_file_bytes` (1024 × 8MiB なら約 8GiB) |
| JSON の長さ / 値の数 / 予算 | 呼び出し側が `JsonParseLimits` で指定 (既定は上限なし) | 解析失敗 (`JsonLimitError`、`limit()` で理由) |
| PASETO トークン / payload の入れ子 | 16KiB / 16 | 検証失敗 |
| PASETO 鍵配布の要素 / 鍵集合の kid | 64 / 256 (kid は 256 バイトまで) | 取得失敗 (`length_error`) / 入れない |
| PASETO 公開鍵の定期取得 | 同時に 1 本 | 取得中の周期は飛ばす |
| PEM | 64KiB | 読み取り失敗 |
| サービス間通信のフレーム (`length`) | 1MiB (`ServiceFrameReader` の引数) | body を待たずに失敗 (接続を切る) |
| CBOR の長さ / 値とキーの数 / 入れ子 | 1MiB / 65536 / 16 (`CborLimits`) | 解析失敗 |
| チェーンの封筒の単位の数 / 深さ | 256 / 8 | 解析失敗 |
| 呼ばれた側の同時に進めるチェーン / 識別の記録 (全体 / 呼び出し元ごと) | 1024 / 256、65536 / 16384 (`ChainHostOptions`) | `CHAIN_BUSY` で断る |
| 1 つのチェーンの、まだ答えていない要求 | 4 | `CHAIN_BUSY` で断る |
| チェーンが持つ値 (1 つ / 1 チェーン) | body の上限の 1/4・入れ子 12 / 4MiB (`ChainHostOptions`) | 値を入れない (`too_large`) |
| 保持しているチェーンの大きさ (全体 / 呼び出し元ごと) | 256MiB / 64MiB (`ChainHostOptions`。値と、単位ごとに 768 バイト) | 新しい受付を `CHAIN_BUSY` で断る |
| 呼ぶ側が持つ 1 チェーンの単位 / 値 | 渡した `unitLimit` / 8MiB (`ChainCallTiming::max_bytes`) | 相手の誤りとして接続を切る |
| 相互認証の TLS で相手が示す証明書 | 32KiB | ハンドシェイクの失敗 |
| サービス間の接続の数 / 1 接続の答えていない要求 / その body の合計 (全接続) | 64 / 256 / 64MiB (`ServiceServerOptions`) | 接続を閉じる / その契約の unavailable |
| サービス間の接続の送信待ち | 4MiB で push を止め、64MiB で切断 (`ServiceLinkOptions`) | 左のとおり |
| サービス間の要求の、答えを待つ数 | 1024 (`ServiceClientOptions`) | 送らずに `unsent` |

ログのメモリは待ち行列の**件数** (8192 件) でだけ抑えている。1 件の `msg` と `fields` の大きさには上限が無く、`Logger::log` は `msg` をそのまま写して積む (呼び出し側は外部入力をそのまま `msg` に入れない)。
Vestigium の 64KiB (先頭 65504 バイト + `…(truncated N)`) は書き出す 1 行の `msg` の上限で、メモリの上限ではない ([仕様](spec/feature/vestigium-augur.md) §1.3)。

### 4.5 構成

ドメインの正本は `spec/domains/*.domain.json`、層の宣言は `.anatomia/layers.json` (下から土台 → プロトコルと契約 → 外部サービスのクライアント → 入口と例)。下の層は上の層を include しない。
OS で中身が変わる部品は `<name>_win.cpp` / `<name>_posix.cpp` に分け、CMake が選ぶ。

```
cpp/
  include/portus/   公開ヘッダ (モジュールごとに 1 つ)
  include/augur/    Augur 契約の C++ 実行時 (生成物。spec/feature/vestigium-augur.md)

  土台 (infrastructure)
  src/core/         platform.hpp / socket.cpp (socket_win.cpp / socket_posix.cpp) / event_loop.cpp / thread_pool.cpp / stop_signal.cpp (stop_signal_win.cpp / stop_signal_posix.cpp) / tcp_conn.cpp / tls.cpp / tls_identity.cpp / tls_client.cpp / tls_mutual.cpp (相互認証) / crypto.cpp / encoding.cpp / url.cpp / env.cpp / id.cpp / util.cpp / file_follow.cpp / follow_file.cpp (follow_file_win.cpp / follow_file_posix.cpp) / civil_date.hpp
                    json.cpp / json_parse.cpp / json_parse_meter.cpp / json_number_read.cpp / json_object_builder.cpp / json_write.cpp / json_number.cpp / json_key_order.cpp / json_wtf8.cpp
  src/text/         iso8601.cpp / js_number.cpp / utf8_decode.cpp / ecma_space.cpp (JS と同じ値になる文字列処理) / markup.cpp (HTML の組み立て)
  src/log/          record.cpp (マスク) / format.cpp / sink.cpp / async_sink.cpp / logger.cpp / vestigium_sink.cpp / vestigium_format.cpp / vestigium_text.cpp / vestigium_day.cpp / vestigium_paths.cpp / vestigium_sweep.cpp / vestigium_os_win.cpp / vestigium_os_posix.cpp (Vestigium 形式) / append_file.cpp / append_handle.cpp (追記専用ハンドル) / ecmascript_blank.cpp

  プロトコルと契約 (domain-logic)
  src/http/         message.cpp (ヘッダ解析) / router.cpp / query.cpp / body.cpp / body_limit.cpp / cors.cpp / reply.cpp / fixed_reply.cpp / server.cpp / websocket_upgrade.cpp / cookie_parse.cpp / cookie_serialize.cpp / http_date.cpp / multipart*.cpp / static_files.cpp / static_file_access.cpp (static_file_os_win.cpp / static_file_os_posix.cpp) / static_path.cpp / static_range.cpp / static_mime.cpp (静的配信)
  src/ws/           frame.cpp / handshake.cpp / socket.cpp / server.cpp / client_handshake.cpp / client.cpp
  src/chain/        cbor_decode.cpp / cbor_encode.cpp / cbor_failure.cpp / service_frame.cpp / service_body.cpp (サービス間のフレーム) / unit_id.cpp / message_names.cpp / message_fields.cpp / message_read.cpp / message_write.cpp (ステートフルプロセスチェーンのメッセージ)
                    tree.cpp / tree_settle.cpp / tree_stop.cpp / tree_remote.cpp (作業の木) / host.cpp / host_send.cpp / host_record.cpp / envelope_split.cpp (受付と push) / call.cpp (呼ぶ側)
  src/paging/       DB の契約 (db.cpp / db_columns.cpp / db_rejected.cpp) / キーセットのページ読み (keyset.cpp)
  src/paseto/       token.cpp (分解と PAE) / claims.cpp / verify.cpp / key_set.cpp / key_ring.cpp / key_refresher.cpp (定期取得)

  外部サービスのクライアント (application)
  src/service/      任意ターゲット portus::service (サービス間の接続): link.cpp (フレームと生存確認) / acceptor.cpp / server.cpp / server_request.cpp (要求を確かめる順番) / dialer.cpp / client.cpp / client_plain.cpp (単発の要求)
  src/net/          channel.cpp (接続と TLS) / cancel_wait.cpp (取り消しの印付きの待ち) / fetch.cpp
  src/redis/        resp.cpp / client.cpp
  src/mqtt/         packet.cpp (組み立てと解析) / client.cpp (購読用クライアント)
  src/push/         vapid.cpp / encrypt.cpp (aes128gcm) / endpoint.cpp (送信先の許可判定) / send.cpp
  src/aws/          sigv4.cpp / credentials.cpp / s3.cpp
  src/ai/           openai.cpp / anthropic.cpp / gemini.cpp / notion.cpp
  src/postgres/     任意ターゲット portus::postgres (libpq): policy.cpp / wire.cpp / connect.cpp / result_copy.cpp / command_outcome.cpp / command_outcome.hpp / connection.cpp / pool_state.cpp / connector_threads.cpp / pool.cpp / transaction.cpp

  tests/            自前の最小テスト枠 + モジュールごとのテスト
  fuzz/             復号器ごとの fuzz のハーネスとコーパス (コーパスは CTest でも流す)
  examples/         最小のサーバ例
```

`include/augur/contract_runtime.hpp` (Augur の生成物) は、inline 関数 `mtime_ms`・`utf8_path` の本体が標準の版 (機能検査マクロ) で変わる。
このヘッダを読む TU は、同じ実行ファイル・共有ライブラリの中で標準の版を C++20 以降にそろえる。libportus は C++23 で読み、
`portus_tests` でも読む TU は C++23 の `portus_tests_cxx23` に置く。C++17 で読めることは、どこにもリンクしない `portus_augur_cxx17_check` で確かめる。
C++17 の TU がこのヘッダを読んで libportus とリンクすると定義が 2 つになる (ODR 違反)。この危険は Augur のテンプレートを直すまで受け入れる
(利用者の Aedilis・Actio は C++23)。直すときは Augur のテンプレートで版ごとに inline namespace へ分けるか、版によらない書き方にして `augur contracts runtime sync` で作り直す。

### 4.6 検証

Actio の C++ 移行で利用するページ読みと DB 境界は [キーセットのページ読み](docs/keyset-page.md) に定める。

- §3 の検証値 (RFC 6455 / RFC 8291 / SigV4) を C++ 版でも照合する
- AddressSanitizer + UndefinedBehaviorSanitizer と ThreadSanitizer で全テストを通す (寿命とスレッドの誤りは C++ で新しく生まれる危険なので、変更のたびに回す)
