# PostgreSQL 接続層 (`portus::postgres`)

Aedilis の C++ 移行の段階 0 (P5、不足 G19)。Actio の `cpp/src/db/postgres_*` を Portus の任意ターゲット `portus::postgres` へ移し、接続方針・接続先・`application_name` を呼び出し側の引数にした。`portus/db.hpp` の契約 (`DbPool` / `DbConnection` / `DbResult`) を libpq で実装する。

## 目的

- PostgreSQL を使う C++ サービス (Actio、Aedilis) が同じ接続層を共用する。期限・上限・結果不明の扱いは Actio の実装をそのまま保つ
- Aedilis が Node 版 (`server/persistence/postgres.ts`) と同じ判断をできるようにする。SQLSTATE による制約違反の判別、影響行数 (`rowCount`)、列名と型 OID、文ごとの SAVEPOINT、`pg_advisory_xact_lock(17502, 2)` 付きのトランザクション、停止時のプールの閉鎖
- PostgreSQL のプロトコルは自作しない。libpq (PostgreSQL の配布物) を呼ぶ

## 呼び出し元

| 利用者 | 段階 | 使うもの |
|---|---|---|
| Aedilis | 段階 1 (`GET /api/health` の `SELECT 1 AS healthy`) | `PostgresPool`、`DbConnection::query` |
| Aedilis | 段階 2 (永続化層 `cpp/src/persistence/`) | `PostgresPool`、`DbConnection::command` (影響行数・列名・型 OID)、`DbRejected::sqlstate()`、`run_postgres_transaction` (advisory lock と SAVEPOINT) |
| Aedilis | 段階 9b の停止処理 | `PostgresPool::close` |
| Actio | 段階 0 後の追従 PR | `actio_postgres` を `portus::postgres` に置き換える (下の移行メモ) |

受付順の直列化 (Node 版の `operations` キュー)、SQLSTATE から `SQLITE_CONSTRAINT_*` への写像、`int8` の安全整数検査、`?` から `$n` への変換は Aedilis 固有なので Aedilis 側に置く。

## ビルド

| `PORTUS_WITH_POSTGRES` | 動作 |
|---|---|
| `AUTO` (既定) | `find_package(PostgreSQL QUIET)` で libpq が見つかれば `portus::postgres` を作る。見つからなければ作らない |
| `ON` | libpq が必須。見つからなければ構成を失敗させる (設定不備を黙って飛ばさない) |
| `OFF` | 作らない |

- `portus` 本体は libpq に依存しない。Memoria・Vestigium など DB を使わない利用者は何も変わらない
- `portus_postgres` は `PUBLIC portus`、`PRIVATE PostgreSQL::PostgreSQL Lorica::boundary Threads::Threads`。公開ヘッダ `portus/postgres.hpp`・`portus/postgres_transaction.hpp` は libpq を含まず、C++17 で読める
- Windows は `-DPostgreSQL_ROOT="C:/Program Files/PostgreSQL/<版>"` を渡す。テストは `libpq.dll` のある `bin` を `PATH` の先頭に足して動かす (CTest の `ENVIRONMENT_MODIFICATION`)。`libpq.dll` が `<libpq のライブラリ>/../bin` に無いとき、`ON` は構成を失敗させ、`AUTO` は `PATH` を変えずに続けてその旨を表示する (静的な libpq や `PATH` 上の DLL ならそのまま動く。テストのための DLL 探しで任意ターゲットを必須にしない)
- 利用側は `add_subdirectory(<portus>/cpp)` の後に `target_link_libraries(app PRIVATE portus::postgres)`

## API

### 接続方針 `PostgresPolicy`

Portus は環境変数を読まない。サービスが自分の env 名 (Aedilis は `AEDILIS_DATABASE_URL`) で URL を読み、値を渡す。先頭 5 項目は Actio の旧 `PostgresPolicy` と同じ順。

| 項目 | 意味 | 範囲 (外れたら `std::invalid_argument`) | Actio | Aedilis |
|---|---|---|---|---|
| `capacity` | 物理接続の上限 (接続中の試行を含む) | 1〜256 | 10 | 4 |
| `acquire_timeout` | 1 回の `acquire` の待ちと接続を合わせた上限 | 0 より大きく 24 時間以下 | 10 秒 | 5 秒 |
| `statement_timeout` | サーバーの `statement_timeout` と、1 コマンドごとのクライアント側の上限 | 同上 | 7 秒 | 10 秒 |
| `keepalive_idle` | TCP keepalive の待ち時間。0 なら keepalive を切る | 0 以上 24 時間以下 | 15 秒 | 任意 |
| `idle_timeout` | 遊休接続をこれより長く置いたら再利用せず閉じる | 0 より大きく 24 時間以下 | 30 秒 | 30 秒 |
| `connect_timeout` | 物理接続 1 本の確立 (`acquire_timeout` の内側) | 0 より大きく 24 時間以下 | 10 秒 (=`acquire_timeout`、旧動作と同じ) | 5 秒 |
| `application_name` | 印字可能な ASCII、63 バイト以下。空なら送らない (libpq の既定) | — | 空 | `aedilis` |

接続パラメーターは `dbname=<URL>` (`expand_dbname=1`) を先頭に置き、その後に `options=-c statement_timeout=<ミリ秒>`、`keepalives`・`keepalives_idle`、`client_encoding=UTF8`、`application_name` を並べる。libpq は後の値を優先するので、URL に同じ設定があっても方針が勝つ。

`keepalive_idle` は秒、上限 `postgres_max_timeout` はミリ秒なので、上限を秒に直して比べる (秒をミリ秒に直すと `std::chrono::seconds::max()` などで桁あふれし、範囲外の値が通ってしまう)。

### TLS と接続先

- Portus は `sslmode` などの TLS の項目を足さない。URL に無ければ libpq の既定 `prefer` になる。`prefer` は TLS を試し、サーバーが断れば平文で続け、証明書を検証しない。経路上の攻撃者は平文へ落とすことも、サーバーになりすますこともできる
- libpq は URL と方針に無い項目を `PG` で始まる環境変数 (`PGSSLMODE` など) と既定値で補う。Portus 自身は環境変数を読まない
- ループバック以外の接続先には、URL に `sslmode=verify-full` と `sslrootcert=<CA の証明書ファイル>` を書く。方針の項目は URL の後に並ぶが TLS の項目を含まないので、URL の値がそのまま使われる
- 呼び出し元の接続先: Aedilis は URL のホストを `localhost`・`127.0.0.1`・`[::1]` に限り、接続前に拒否する (Aedilis の C++ 移行設計 runtime.md §3.5)。Node 版の `pg` も URL に `sslmode` が無ければ TLS を使わないので、段階 1・2 で動作は変わらない。Actio の接続先をループバック以外にするときは、Actio が渡す URL に上の項目を書く
- 方針に TLS を強制する項目 (`require_tls` など) は足していない。ループバック以外へ繋ぐ呼び出し元が出たときに、その呼び出し元とテストと一緒に足す
- TLS を確立する前の中間者に関わる libpq の脆弱性 (CVE-2021-23222、CVE-2024-10977) があるため、libpq は修正済みの版を使う ([依存の棚卸し](../../docs/dependency-audit.md))

### プール `PostgresPool`

```cpp
#include "portus/postgres.hpp"
using namespace std::chrono_literals;

portus::PostgresPolicy policy{4, 5000ms, 10000ms, 0s, 30000ms, 5000ms, "aedilis"};
portus::PostgresPool pool(database_url, policy);   // ここでは接続しない
auto lease = pool.acquire(std::chrono::steady_clock::now() + 5s);
auto result = lease->command({"UPDATE facility_cache SET allow_overlap = $1 WHERE facility_id = $2",
                              {"1", facility_id}, 0}, deadline);
if (result.affected_rows > 0) { /* Node 版の info.changes > 0 */ }
```

| 関数 | 動作 |
|---|---|
| `PostgresPool(url, policy)` | URL は `postgres://` か `postgresql://` で始まり 16KiB 以下・NUL なし。違反と方針の範囲外は `std::invalid_argument` (文言に URL を含めない)。接続は `acquire` まで作らない |
| `acquire(deadline)` | `min(deadline, 今 + acquire_timeout)` までに排他的な貸し出しを返す。遊休接続は後入れ先出しで再利用し、最も新しいものが `idle_timeout` を過ぎていれば全遊休接続を閉じる。新しい接続は `min(期限, 今 + connect_timeout)` までに作る。閉じた後は `std::logic_error("PostgreSQL pool closed")` |
| 貸し出しの破棄 | `CONNECTION_OK` かつ `PQTRANS_IDLE` の接続だけを遊休へ戻す。トランザクションの途中で手放した接続、閉じた後に返った接続は閉じる |
| `close(deadline)` | 新しい貸し出しを断り、遊休接続を閉じ、貸し出し中の接続と接続の試行が戻るのを期限まで待つ。全部戻れば `true`。何度でも呼べる |
| デストラクタ | `close` と同じく受付を止め、走っている接続の試行のスレッドを join する。貸し出し中の接続は待たない (貸し出しはプールより長く生きてよく、返却時に閉じられる) |

### 結果の記述と影響行数 (`portus/db.hpp`)

`DbConnection::command(query, deadline)` は `query` と同じ前検査と上限で、行に加えて列と影響行数を返す。既存の `query` と `DbResult::append` はそのまま。列の記述と件数を読むのは `command` のときだけ (`DbResult::wants_metadata()` が真)。`query` は Actio と同じく行だけを読み、列数は行ごとに検査し、列名を結果の予算に数えない。

```cpp
struct DbColumn { std::string name; std::uint32_t type_oid; };   // 型 OID (int8 は 20、text は 25、float8 は 701)
struct DbCommandResult {
    std::vector<DbColumn> columns;   // 行を返さないコマンドでは空
    std::vector<DbRow> rows;
    std::uint64_t affected_rows = 0; // PQcmdTuples。INSERT/UPDATE/DELETE/SELECT など。数の無いコマンドは 0
};
```

- 列名は 1 列 1KiB (`db_max_column_name_bytes`) まで、列数は 128 まで。列名のバイト数は値と同じ結果全体の 16MiB に数える (Lorica の `checked_add`)。記述は 1 コマンドに 1 回で、2 回目は `std::logic_error`
- 列の記述は single-row mode の最後の結果 (`PGRES_TUPLES_OK`) から取る。行が 0 件でも列は返る
- `PQcmdTuples` が 20 桁を超える・数字以外を含む・64 ビットを超える場合は `DbDisconnected` (コマンドは効いた可能性があり、件数が読めないため結果不明として扱う)

### 拒否された文 `DbRejected` (`portus/db.hpp`)

```cpp
class DbRejected : public std::runtime_error {
public:
    DbRejected(const char* message, std::string_view sqlstate);
    std::string_view sqlstate() const noexcept;   // "23505" など。無ければ空
};
```

- サーバーが応答を完了したエラーに付く。持つのは SQLSTATE だけで、値・detail・hint・サーバーのメッセージは持たない。文言は Actio と同じ `PostgreSQL statement rejected`
- `[0-9A-Z]` 5 文字でない SQLSTATE は捨てて空にする。コピーで例外を投げない
- `std::runtime_error` の派生なので、`std::runtime_error` で受けていた既存の呼び出し側はそのまま動く

### トランザクション補助 (`portus/postgres_transaction.hpp`)

```cpp
portus::PostgresTransactionOptions options;
options.advisory_lock = portus::PostgresAdvisoryLock{17502, 2};
options.statement_savepoint_prefix = "aedilis_statement_";
options.nested_savepoint_prefix = "aedilis_nested_";

auto inserted = portus::run_postgres_transaction(pool, deadline, options, [&](portus::PostgresTransaction& tx) {
    try {
        tx.statement({"INSERT INTO attendance (id, nonce) VALUES ($1, $2)", {id, nonce}, 0});
    } catch (const portus::DbRejected& rejected) {
        if (rejected.sqlstate() != "23505") throw;
        return false;   // 重複。トランザクションは続けられる
    }
    return true;
});
```

| 呼び出し | 発行する SQL |
|---|---|
| `run_postgres_transaction(connection 又は pool, deadline, options, work)` | (pool なら `acquire`) → `BEGIN` → (指定時) `SELECT pg_advisory_xact_lock(k1, k2)` → `work(tx)` → `COMMIT`。どこかで例外が出たら `ROLLBACK` を試み (失敗は捨てる)、**元の例外をそのまま**投げ直す。戻り値は `work` の戻り値。接続が `BEGIN` を送る前に `std::logic_error` で断った場合は `ROLLBACK` を送らない (下) |
| `tx.statement(query)` | `SAVEPOINT <statement 接頭辞><n>` → 文 → `RELEASE SAVEPOINT …`。文が失敗したら `ROLLBACK TO SAVEPOINT …` → `RELEASE SAVEPOINT …` の後に元の例外を投げる。戻り値は `DbCommandResult` |
| `tx.nested(work)` | `SAVEPOINT <nested 接頭辞><n>` → `work(tx)` → `RELEASE SAVEPOINT …`。失敗時は `ROLLBACK TO` と `RELEASE` の後に work の例外をそのまま投げる |

- `<n>` はトップレベルのトランザクションごとに 0 から数える 1 本のカウンタで、文と入れ子で共用する (Node 版と同じ。例 `aedilis_statement_0`、`aedilis_nested_1`、`aedilis_statement_2`)
- 接頭辞は `[a-z_][a-z0-9_]*` で 40 バイト以下。違反は SQL を出す前に `std::invalid_argument`。既定は `portus_statement_` と `portus_nested_`
- advisory lock の鍵は整数を書式化して SQL に埋める (`SELECT pg_advisory_xact_lock(17502, 2)` と Node 版と同じ文)。呼び出し側の文字列は埋め込まない
- SAVEPOINT を戻せなかった場合 (戻す途中の切断など)、`statement` は元の例外を投げるが、以後の `statement`・`nested`・`COMMIT` は戻せなかった原因の例外を投げ直す。重複として受け流しても、壊れたトランザクションが確定することはない。`tx.usable()` で状態を見られる
- 期限は 1 つで、`BEGIN` から `COMMIT`・`ROLLBACK` まで共有する。各コマンドはさらに `statement_timeout` で切られる。期限切れで `ROLLBACK` を送れなかった接続は、返却時に `PQTRANS_IDLE` でないので閉じられ、サーバー側で巻き戻る
- `tx.connection()` で SAVEPOINT なしの文も発行できる (失敗するとトランザクション全体が中断状態になる)
- 入れ子は `tx.nested` で書く。`run_postgres_transaction(tx.connection(), ...)` は、接続が既にトランザクション中なので `BEGIN` を送る前に `std::logic_error` で断られる。このとき `ROLLBACK` は送らず、外側のトランザクションはそのまま続けられる (`BEGIN` を送った可能性がある失敗、つまり `std::logic_error` 以外のときだけ `ROLLBACK` を試みる)

## 上限

| 対象 | 上限 | 超えたとき |
|---|---|---|
| SQL・パラメーター・行・列・値・結果全体 | `db.hpp` の既存値 (64KiB・64 個・1024 行・128 列・1MiB・16MiB) | `std::invalid_argument` / `std::length_error`。読み途中の接続は捨てる |
| パラメーターのコピー | Lorica `input_budget` (値の合計 16MiB、64 個) | `std::length_error` |
| 列名 | 1 列 1KiB、結果全体の 16MiB に合算 | `std::length_error` |
| 値の範囲 | Lorica `byte_view` と `narrow` で長さを確かめてからビューにする | `std::length_error` |
| 接続 URL | 16KiB | `std::invalid_argument` |
| 物理接続と接続の試行のスレッド | `capacity` (最大 256) | 待ち、期限で `DbTimeout` |
| 時間 | 各タイムアウト 24 時間以下。待ち・接続・文は単調時計の絶対期限 | `DbTimeout` |

## 失敗の扱い

Actio の動作を保ち、拒否に SQLSTATE を足した。

| 状況 | 例外 | 物理接続 |
|---|---|---|
| プールの待ちが期限切れ | `DbTimeout("PostgreSQL pool wait expired")` | — |
| 接続が期限内に終わらない | `DbTimeout("PostgreSQL connect deadline expired")`。試行は枠を持ったまま最後まで走り、遅れて繋がった接続は遊休へ戻る | — |
| 接続の失敗 | `DbDisconnected("PostgreSQL connection failed")` (接続文字列・サーバーの文言を含めない) | 閉じる |
| サーバーが取り消した (`57014`) | `DbTimeout("PostgreSQL statement canceled")` | 残す (トランザクション中なら中断状態) |
| その他の SQLSTATE 付きエラー | `DbRejected` (`sqlstate()` に値) | 残す (トランザクション中なら中断状態。SAVEPOINT で戻せる) |
| `COMMIT` が `ROLLBACK` のタグで返った | `DbRejected` (`sqlstate()` は空) | 残す |
| 中断状態 (`PQTRANS_INERROR`) のトランザクションへの `commit`、トランザクション中の `begin` | `std::logic_error` (SQL を送らない。`run_postgres_transaction` は断られた `begin` の後に `ROLLBACK` も送らない) | 残す |
| SQLSTATE の無いエラー (libpq が作る通信断) | `DbDisconnected("PostgreSQL command response lost")` | 捨てる |
| 送信・受信の失敗、クライアント側の期限切れ、上限超過、COPY などの想定外応答、件数の読めないタグ、最終結果が 2 つ | 各例外 | 捨てる (途中まで読んだ応答をプールに戻さない) |
| 捨てた貸し出しを再び使う | `DbDisconnected("PostgreSQL lease invalidated")` | — |
| 接続の試行のスレッドを作れない (OS の資源切れ) | `DbDisconnected("PostgreSQL connection thread unavailable")`。試行は走らせず、枠は `acquire` を抜けるときに返る | — |

`DbDisconnected` は書き込みの結果が不明であることを表す。`COMMIT` の応答を受け取れなかった更新は、対象 ID で結果を確かめてから再開する。

## スレッドと停止

- `acquire`・`query`・`command`・トランザクション補助・`close`・プールのデストラクタはどれもブロックする。`acquire` は最長 `acquire_timeout`、各コマンドは最長 `statement_timeout` (どちらも 24 時間まで) 待ち、デストラクタは接続の試行が終わるまで待つ。ワーカースレッドから呼び、イベントループのスレッドからは呼ばない。`worker_threads = 0` (ハンドラをループ上で直接動かす構成) のハンドラからも呼ばない (DESIGN.md §4.3)
- 貸し出しは 1 つのワーカーだけが使う。プール自体はスレッド安全で、どのワーカースレッドからでも `acquire` できる
- libpq は接続開始時にホスト名を同期的に解決するため、接続は別スレッドで行う。Actio は `std::thread::detach` していたが、Portus では join できるスレッドにしてプールが持つ。終わったスレッドは次の接続開始時に join し、残りは `close` が全接続の返却を見届けた後とデストラクタで join する。試行は枠を 1 つ持つので、同時に走るのは `capacity` 本まで
- スレッドを作れなかったとき (`std::thread` の `std::system_error`) は、その接続開始で回収した終わったスレッドも join してから失敗を返す (join していない `std::thread` を破棄するとプロセスが終わるため)。プールはこれを `DbDisconnected` にして投げ、1 回の `acquire` の失敗で済ませる
- 試行は接続の期限で終わる。ただし libpq 内のホスト名解決 (`getaddrinfo`) には期限が効かないため、デストラクタはその分だけ待つことがある。接続先は IP アドレスか `localhost` にすると避けられる
- 停止の順は、新しい要求を止める → HTTP を drain → `close(期限)` → プールを破棄 (Aedilis の停止順は G18)

## テスト

`portus_postgres_tests` (`tests/main.cpp` の自前の枠。libpq が要るので `portus_tests` とは別の実行ファイル)。DB も外部サービスも使わない。公開ヘッダは C++17 でコンパイルされる。

| ファイル | 内容 |
|---|---|
| `tests/postgres_policy_test.cpp` | Actio・Aedilis の方針を受け付ける。容量・各タイムアウト・keepalive・`application_name` の範囲外を拒否。keepalive は 24 時間ちょうどを受け、`std::chrono::seconds::max()`・`min()` を拒否 (桁あふれしない比較)。URL の形・NUL・長さ。接続パラメーターの順 (URL が先頭)、`options`・`keepalives`・`application_name` の値 |
| `tests/postgres_wire_test.cpp` | Actio の行コピーのテストの移植 (`PQmakeEmptyPGresult` で作った行の NULL・空文字・値)。値・列数の上限。列名と型 OID の記述。single-row mode の行と最終結果。`query` は列を記述しない (行の無い 129 列の最終結果を `query` は受け、`command` は `std::length_error`)。SQLSTATE の分類 (`57014` は `DbTimeout`、`23505` は `DbRejected`、形の悪い値は空、SQLSTATE なしは `DbDisconnected`)。想定外応答、未完了、`COMMIT` のタグ違い。`PQcmdTuples` の解析 |
| `tests/postgres_transaction_test.cpp` | 記録用の偽接続で発行順を固定する。`BEGIN` → lock → SAVEPOINT → 文 → RELEASE → `COMMIT`。`23505` の後も続行でき、カウンタは入れ子と共用。業務例外は `ROLLBACK` して型を保つ。入れ子の失敗は入れ子だけ戻す。SAVEPOINT を戻せないと `COMMIT` しない (文の `ROLLBACK TO`・`RELEASE` の失敗、入れ子の `ROLLBACK TO` の失敗)。`BEGIN`・`COMMIT` の失敗 (`23503` は SQLSTATE を保つ)。`ROLLBACK` の失敗は捨てて業務例外をそのまま投げる。同じ貸し出しで 2 回目の `BEGIN` が断られても外側を `ROLLBACK` しない。接頭辞の検査と負の鍵。プールからの 1 回の貸し出し |
| `tests/postgres_pool_state_test.cpp` | プールの枠の数え方 (`PoolState`)。遊休接続の後入れ先出しの再利用、最も新しい遊休接続が `idle_timeout` を過ぎたら全遊休接続を閉じて枠を返すこと、保持しない返却と空の返却が枠を返すこと、閉じた後の取得の拒否と返却された接続の破棄、未接続のハンドルを再利用しないこと。接続しない libpq のハンドル (`PQconnectStart` に未知の項目を渡して `CONNECTION_BAD` にしたもの) を使い、ネットワークに触れない。接続済みのハンドルを保持する側は実 DB のテストで確かめる |
| `tests/postgres_connector_threads_test.cpp` | スレッドの生成を差し替え、生成の失敗が回収済みのスレッドを join してから `std::system_error` を投げること (プロセスを終わらせない)、試行を走らせずに捨てること、`join_all` の後も新しい試行を受けること |
| `tests/postgres_pool_test.cpp` | 不正な URL・方針の拒否 (Actio の `invalidConfiguration`)。期限切れの取得は接続せず `DbTimeout` (Actio の `expiredAcquisition`)。閉じたプールは即座に drain し、以後の取得を断る。ループバックの使われていないポートへの接続の試行が期限で終わり、`close` が枠の返却を待って `true` を返す |
| `tests/db_test.cpp` (`portus_tests`) | `command` の列・型・影響行数、`DbResult::wants_metadata` が `command` で真・`query` で偽、記述の上限と結果全体の予算の共有、`DbRejected` の SQLSTATE 検査と `std::runtime_error` 互換 |

実 DB のテスト `portus_postgres_live_tests` (`tests/postgres_live_test.cpp`) は常にビルドし、`-DPORTUS_POSTGRES_LIVE_TESTS=ON` のときだけ CTest に登録する。接続先は実行時の環境変数 `PORTUS_POSTGRES_TEST_URL` から読み (ビルド成果物に秘密を残さない)、無ければ失敗する (黙って飛ばさない)。一時表だけを使い、影響行数・列名・型 OID・`application_name`・`statement_timeout`、`23505`・`23502` と値を含まない文言、SAVEPOINT からの復帰 (`PQTRANS_INERROR` の後の `ROLLBACK TO SAVEPOINT`)、SAVEPOINT なしの中断で `COMMIT` を断ること、サーバー側の取り消しで接続が残ること、プールの再利用と `close` を確かめる。

テストの実行 (CTest・サニタイザ) は人間の許可を得てから行う。

## Actio の追従 PR への移行メモ

`actio_postgres` を `portus::postgres` に置き換える。C-29 の契約値 (`{10, 10s, 7000ms, 15s, 30s}`) は Actio の方針として Actio に残す。

| Actio の現行 | 置き換え先 |
|---|---|
| `src/db/postgres_wire.{hpp,cpp}` | Portus `src/postgres/wire.*` (`send_query`・`read_result`・`wait_socket`・`require_time`)、`connect.*` (`connect_postgres`)、`result_copy.*` (`append_row`) |
| `src/db/postgres_connection.{hpp,cpp}` | Portus `src/postgres/connection.*` と `command_outcome.*`。拒否は `std::runtime_error` から派生の `DbRejected` になり、文言は同じ |
| `src/db/postgres_pool.cpp` (`PoolState`・`Lease`・`PostgresPool`) | `portus::PostgresPool` (`include/portus/postgres.hpp`)。接続のスレッドは detach から join に変わる |
| `include/actio/postgres.hpp` の `makePostgresPool(url)` | 残す。中身を `std::make_unique<portus::PostgresPool>(std::move(url), db::postgresPolicy())` にする (URL の検査と `std::invalid_argument` は Portus が行う) |
| `makeInjectedPostgresPool()` (`DATABASE_URL`) | 残す (env 名は Actio の決定。Portus は env を読まない) |
| `src/db/postgres_policy.{hpp,cpp}` | 残す。`struct PostgresPolicy` を `using PostgresPolicy = portus::PostgresPolicy;` に替え、`postgresPolicy()` は `{10, 10s, 7000ms, 15s, 30s, 10s, ""}` を返す (`connect_timeout` を `acquire_timeout` と同じにすると旧動作と同じ。`application_name` は空で、旧動作と同じく送らない) |
| `contracts/postgres_policy.hpp` (C-29) | 残す。比較は `std::chrono` の型をまたいで成り立つので述語は変えなくてよい |
| `write_transaction.hpp` の `inWriteTransaction` | そのまま使えるが、`portus::run_postgres_transaction` (lock なし) でも同じ順になる。置き換えは任意 |
| `tests/postgres.cpp` (`actio_postgres_boundary`) | 行コピーの部分は Portus の `pg_row` に移った。Actio 側は方針の値 (C-29)・`makePostgresPool("")` の拒否・期限切れの取得を `actio::makePostgresPool` 越しに確かめる形に縮める |
| CMake | `actio_postgres` を消し、`PORTUS_WITH_POSTGRES=ON` を指定して `portus::postgres` をリンクする。`find_package(PostgreSQL REQUIRED)` と Windows の `libpq.dll` の経路はそのまま使える |

## 既存の利用者への影響

- `portus/db.hpp` は追加だけ (`DbColumn`・`DbColumnView`・`DbCommandResult`・`DbRejected`・`DbResult::describe`・`DbResult::set_affected_rows`・`DbResult::wants_metadata`・`DbConnection::command`・`db_max_column_name_bytes`)。既存の `query`・`append`・純粋仮想関数は変えていない。`query` は列の記述も件数の読み取りもしないので、列数の検査 (行ごと) と結果の予算は Actio と同じ。`DbResult` に私的メンバーが増え、私的コンストラクターが `command` かどうかを受け取るようになったが、構築できるのは `DbConnection` だけで、Portus はソースで取り込むので ABI の問題も無い
- `DbConnection::begin` の説明に「送る前の拒否は `std::logic_error`」を足した (`PostgresConnection` の動作どおり。トランザクション補助がこれを頼りに `ROLLBACK` を省く)
- 既存のテストの期待値は変えていない

## 未対応 (呼び出し側で扱う)

- 1 文 1024 行・64 パラメーターの上限は変えていない。Node 版の上限なしの一覧は Aedilis 側で `LIMIT` かキーセットのページ読みにする
- 型 OID から値への変換 (`int8` の安全整数、`float8`、`bool`、`json`) は Aedilis の `value_codec` が行う。結果の値は全列テキストのまま
- NUL を含む文字列の引数は `db.hpp` の前検査で拒否する (Node 版は PostgreSQL のエラー)
