# Vestigium 形式のログと Augur の C++ 実行時

C++ 移行の段階 0 (Aedilis `spec/feature/cpp-migration/stage0-portus.md` の P6)。Aedilis の C++ 移植の不足 G16 (Vestigium 形式の `LogSink`) と G20 (Augur の C++ 実行時が利用側に公開されていない) を Portus に足す。

- 呼び出し元: Aedilis の段階 1 (`cpp/src/runtime/` の起動。Node 版の `installVestigium({ serviceCode: 'ae', captureConsole: true, pinoTransport: false })` の置き換えと、`augur.contracts.json` の C-1 以降の契約の観測)。他の C++ 移行サービスも同じ形で使う。
- Actio は後の PR で、自前の `cpp/include/augur/contract_runtime.hpp` を本 PR の公開ヘッダに置き換える。
- 正本: ログ 1 行の形と置き場所は Vestigium の `DESIGN.md` §2 (Concordia の reader と Excubitor の file-tail がこの形で読む)。Augur の実行時は Augur の `templates/contract-runtime/contract-runtime.hpp`。

## 1. Vestigium 形式の出力先 (`portus/vestigium.hpp`)

### 1.1 使い方

```cpp
#include "portus/log.hpp"

portus::LoggerOptions options;
options.vestigium_service_code = "ae";	//<VESTIGIUM_LOGS_DIR または <cwd>/logs>/ae/YYYY-MM-DD.jsonl へも書く
portus::Logger log = portus::create_logger(options);	//標準出力・標準エラー (ConsoleSink、Portus の形式) と Vestigium の両方へ書く
log.info("[aedilis] listening on http://localhost:17502");
```

出力先を自分で組むときは `portus::VestigiumSink` を `SinkList` に入れる。

```cpp
#include "portus/vestigium.hpp"

portus::VestigiumSinkOptions vestigium;
vestigium.service_code = "ae";		//必須
vestigium.logs_dir = "";			//UTF-8。空白だけなら VESTIGIUM_LOGS_DIR、それも空白だけなら <cwd>/logs
vestigium.retention_days = 14;		//0 で掃除しない。0〜3650
vestigium.capture_console = true;	//warn 以上を channel "stderr" にする
vestigium.sweep_interval_ms = 60 * 60 * 1000;	//掃除の間隔。0 で掃除しない (構築時も)。0〜3650 日
auto sink = std::make_shared<portus::VestigiumSink>(vestigium);
portus::Logger log("", portus::LogLevel::Info, { std::make_shared<portus::AsyncSink>(portus::SinkList{ std::make_shared<portus::ConsoleSink>(false), sink }) });
```

| API | 中身 |
|---|---|
| `VestigiumSink(VestigiumSinkOptions)` | 不正なサービスコード・保持日数・掃除の間隔、Windows で UTF-8 として読めない `logs_dir` は `std::invalid_argument`。構築時に自分のディレクトリだけを掃除する。ディレクトリは最初の書き込みで作る |
| `VestigiumSink::write(const LogRecord&)` | 1 レコードを OS の追記 1 回で書く (バッファしない)。I/O の失敗は投げない |
| `VestigiumSink::service_code()` / `service_dir()` | 小文字にしたコードと `<logs_dir>/<code>` (絶対パス) |
| `normalize_vestigium_service_code(code)` | ASCII の大文字を小文字にしてから `^[a-z0-9][a-z0-9_-]{0,63}$` を満たせば返す。満たさなければ空 |
| `truncate_vestigium_message(msg)` | UTF-8 として整え、64KiB を超えたら切り詰める (1.3) |
| `format_vestigium_line(rec, ts, service, channel, pid)` | 1 行 (改行を含む) を作る |
| `vestigium_channel_for(level, capture_console)` | `channel` の振り分け |
| `sweep_vestigium_logs(service_dir, retention_days, now_ms)` | 保持期間を過ぎたファイルを消し、数を返す (1.5) |

`LoggerOptions::vestigium_service_code` を指定すると、`create_logger` は `ConsoleSink` (と `dir` 指定時の `DailyFileSink`) に加えて `VestigiumSink` (既定の置き場所・保持 14 日・掃除の間隔 1 時間・`capture_console = true`) を足す。`async = true` (既定) なら書き込みは専用スレッドで行う。不正なコードなら `create_logger` が `std::invalid_argument` を投げる。標準出力・標準エラーへは Node 版と違う形で出す (1.6)。

### 1.2 置き場所と 1 行の形

- 置き場所: `<logs_dir>/<service_code>/YYYY-MM-DD.jsonl`。日付は UTC で、`LogRecord::epoch_ms` から決める (0 なら書く時点の時刻)。UTC の日付が変わった最初の書き込みで次のファイルを開く。追記専用 (下記)、UTF-8、改行は LF。
- `logs_dir`: 指定値が空白だけでなければそれ、次に環境変数 `VESTIGIUM_LOGS_DIR`、どちらも空白だけなら `<cwd>/logs`。Node の `resolveLogsDir` と同じく、空白だけかの判定にだけ trim を使い、パスには元の値を使って絶対パスにする (`.` と `..` を畳む)。
  - 「空白」は JavaScript の `String.prototype.trim` が落とす文字と同じ集合 (ECMAScript の WhiteSpace と LineTerminator): U+0009〜U+000D、U+0020、U+00A0、U+1680、U+2000〜U+200A、U+2028、U+2029、U+202F、U+205F、U+3000、U+FEFF。U+0085 と U+180E は空白ではない。
  - `logs_dir` は UTF-8 として、環境変数は Windows では UTF-16、他では UTF-8 として (Node の `process.env` と同じ読み方) 判定する。UTF-8 の不正な並びは空白ではない (JavaScript の文字列では U+FFFD になる)。
- ファイルは追記専用で開き、1 行を OS の追記 1 回で書く (stdio のバッファを通さない)。同じ日のファイルへ別のプロセスや同じコードの別の `VestigiumSink` が並行して書いても、行が混ざらず上書きもしない (Node 版の `fs.createWriteStream(flags 'a')` と同じ)。ハンドルは子プロセスへ継承しない。
  - Windows: `CreateFileW` に `FILE_APPEND_DATA` だけを渡して開き (`FILE_WRITE_DATA` を持たないので `WriteFile` は常に末尾へ書く)、他のプロセスの読み・書き・削除・改名を妨げない (`FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE`)。UCRT の `"ab"` は書くたびに末尾へ seek してから書くので、他の書き手と同じ位置に書いて行を上書きしうる。使わない。
  - POSIX: `open(O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0666)` と `write`。
  - OS が 1 行の一部しか受け取らなかったときだけ、残りを続けて書く (ディスクが一杯のときなど)。
- Windows: 環境変数は `_wdupenv_s` でワイド文字のまま読み、ファイルはワイド文字のパスで開く (ANSI コードページを通さないので日本語のパスでも化けない)。`logs_dir` の指定値は UTF-8 として変換する。
- 1 行は `JSON.stringify` と同じキー順で、末尾に `\n`。

  ```json
  {"ts":1765328523456,"level":"info","service":"ae","channel":"app","msg":"[aedilis] listening on http://localhost:17502","pid":12345}
  {"ts":1779843000123,"level":"warn","service":"ae","channel":"stderr","msg":"boot\ncomplete","pid":12345,"ctx":{"req_id":"abc"}}
  ```

  - `ts`: エポックミリ秒 (整数)。
  - `level`: `trace` `debug` `info` `warn` `error` `fatal`。`LogLevel` に `Trace` と `Fatal` を足し、`Logger::trace` / `Logger::fatal` を足した。
  - `service`: 小文字にしたサービスコード (ディレクトリ名と同じ)。
  - `channel`: `capture_console` が真なら `warn` `error` `fatal` は `stderr`、他は `app` (Node 版の `console.warn` / `console.error` の取り込みと同じ)。偽ならすべて `app`。
  - `msg`: `LogRecord::msg` を 1.3 で整えたもの。改行などは JSON の文字列としてエスケープするので 1 レコード 1 行を保つ。
  - `pid`: プロセス ID (`_getpid` / `getpid`)。
  - `ctx`: `LogRecord::fields` (Logger が秘匿キーをマスクしたもの)。空なら `ctx` のキーごと書かない。
  - `LogRecord::time` と `scope` は書かない (Vestigium の形に無い)。必要なら呼び出し側で `fields` に入れる。
- 文字列のエスケープは `json_quote` を使う。D-2 (JSON 出力を `JSON.stringify` にそろえる) が入るとそれに従う。現状は `\b` `\f` 0x7F を `\u0008` などで出すが、読む側が解析した値は同じ。

### 1.3 msg の整形と上限

- 不正な UTF-8 は WHATWG の復号と同じく、最大の部分列ごとに U+FFFD 1 つにする (Node では JavaScript の文字列が常に正しい Unicode なので、それに合わせる)。`ctx` の文字列は整形しない。
- 整えた後のバイト数が 65536 (`kVestigiumMaxMessageBytes`) を超えたら、先頭 65504 バイト (`kVestigiumKeptMessageBytes`) に `…(truncated <整えた後のバイト数 − 65504>)` を足す。65504 バイト目が文字の途中なら、その文字は U+FFFD 1 つになる (Node の `Buffer#subarray(...).toString('utf8')` と同じ)。
- 長さの計算は Lorica の `checked_add` で行う。整えた後の長さは数えるだけで作らないので、入力がどれだけ大きくても作る文字列は 64KiB 程度に収まる。1 行の大きさの計算も `checked_add` で行い、溢れるなら `std::length_error` (出力先は捨てて通知する)。

### 1.4 失敗時の動作

- ディレクトリを作れない・開けない・書けないときは投げずにその行を捨て、`[vestigium] write failed: <段階>: <理由>` を標準エラーへ書く。失敗が続く間は 1 回だけ書き、書き込みが成功したら次の失敗でまた書く (Node 版は失敗のたびに書く)。Windows の OS エラーは各国語の文が ANSI コードページで出るので `system error <番号>` にする。
- 開けなかったときは次の書き込みで開き直す。書けなかったときはファイルを閉じて次の書き込みで開き直す。
- ファイルを開いたとき、空でなく改行で終わっていなければ (前の書き込みが途中で失敗した、書き手が行の途中で異常終了した)、次の行の前に改行を足して同じ 1 回の追記で書く。読む側は切れた行だけを捨て、次の行は読める。他の書き手が書いている最中に開いて余分な改行を足すことがあるが、空行は Vestigium の reader (`parse` の trim、`recent` / `tail` の空行の除外) が読み飛ばす (Node 版は改行を足さない)。

### 1.5 保持期間の掃除

- `retention_days` (既定 14) を過ぎたファイルを消す。0 で掃除しない。
- 対象は `<service_dir>` 直下の普通のファイルで、名前が `^(\d{4})-(\d{2})-(\d{2})\.jsonl(\.gz)?$` のもの。年・月・日のどれかが 0 の名前は対象外。範囲外の月・日は `Date.UTC` と同じく繰り上げる (`2025-13-01` は 2026-01-01)。今日 (UTC) の日付で始まる名前は残し、日付が (UTC の今日 0 時 − `retention_days` 日) より前のものを消す。シンボリックリンクとディレクトリは触らない。ASCII 以外を含む名前は対象外。
- 構築時に 1 回、その後は `sweep_interval_ms` (既定 1 時間、`kVestigiumSweepIntervalMs`) たった後の最初の書き込みで行う。`sweep_interval_ms` が 0 なら構築時も掃除しない (Vestigium の `sweepIntervalMs: 0` と同じ)。上限は 3650 日 (`kVestigiumMaxSweepIntervalMs`。steady_clock の刻みへ直しても溢れない)。
- **Node 版との意図した差**:
  - Node 版は `<logsDir>` 直下の**全サブディレクトリ** (他サービスのログ) を掃除する。C++ 版は自分の `<service_dir>` だけを掃除する。他サービスの保持期間は各サービスの責務で、`VESTIGIUM_LOGS_DIR` を共有する他サービスのログを消さない (Aedilis `runtime.md` §7.6・§10.4)。
  - Node 版は 1 時間ごとのタイマー (`unref`) で掃除する。C++ 版はタイマーのスレッドを持たず、1 時間たった後の最初の書き込みで掃除する。書き込みの無い間は掃除が遅れる (その間ファイルは増えない)。
  - 消せなかったファイルは `removed` に数えず `kept` に数える (Node 版は `removed` に入れる)。

### 1.6 既存の利用者への影響

- `LogLevel` に `Trace` (5) と `Fatal` (50) を足した。`parse_level` は `trace` と `fatal` を受けるので、`LOG_LEVEL=trace` は以前の「既定 (info) に戻る」から `Trace` に変わる。`LOG_LEVEL=fatal` も同様。他の値の扱いは変わらない。
- `ConsoleSink` は `fatal` を標準エラーへ出す (warn 以上)。`format_pretty` は `TRACE` / `FATAL` と出す。
- `LogRecord` の末尾に `epoch_ms` を足した (位置による集成体初期化を壊さないよう末尾に置く)。`Logger` と `AsyncSink` (捨てた件数の行) が入れる。`format_json` と `DailyFileSink` の出力は変わらない。
- **Node 版との意図した差 (標準出力・標準エラー)**: Node 版の `installVestigium({ captureConsole: true })` は、ファイルに書いたうえで元の標準出力・標準エラーへ `msg` の文字列をそのまま出す (Aedilis `runtime.md` §7.6 の二重出力)。`create_logger` の `ConsoleSink` は Portus の形式 (`<ISO 時刻> INFO  [scope] msg key=value`、`json = true` なら `format_json` の 1 行) で出す。Vestigium のファイル (Concordia の reader と Excubitor の file-tail が読むもの) は Node 版と同じ形。標準出力をバイト単位で Node 版にそろえる必要がある利用者 (Aedilis の段階 1 で必要と判断した場合) は、`msg` をそのまま書く `LogSink` を自分で用意し、`create_logger` を使わずに `SinkList` を組む (1.1 の 2 つめの例)。

## 2. Augur の C++ 実行時 (`augur/contract_runtime.hpp`)

### 2.1 公開

- `cpp/src/paging/augur/contract_runtime.hpp` (版 2、非公開) を消し、`cpp/include/augur/contract_runtime.hpp` (版 3) を公開した。中身は Actio の `cpp/include/augur/contract_runtime.hpp` とバイト単位で同じで、Augur のテンプレート (`CONTRACT_RUNTIME_TEMPLATE_VERSION = 3`) から生成したもの。手で直さず、Augur のテンプレートを直して `augur contracts runtime sync` で作り直す (`augur.contracts.json#runtimeFile` を新しい場所に変えた)。
- `portus::portus` の公開インクルードディレクトリ (`cpp/include`) にあるので、利用側も Portus 内部も同じ `#include "augur/contract_runtime.hpp"` で読む。`target_include_directories` の `PRIVATE src/paging` は不要になったので外した。
- 版 3 は版 2 に、`ContractSpec::sample` (既定 1.0) による成功の観測の標本抽出と、テスト用の `augur::testing::random_override()` を足したもの。Portus 内部の契約 (C-1〜C-7) は `sample` を指定しないので、観測の動作は変わらない。
- ODR: 版 2 の Portus と版 3 の Actio を同じ実行ファイルにリンクすると `augur::ContractSpec` などの定義が食い違っていた。両方が版 3 の同じ内容になったので、Actio が自前の写しを持ったままでも食い違わない。Actio は後の PR で写しを消し、Portus の公開ヘッダを読む。別の版の写しを持つ利用者は、`augur contracts runtime sync` で同じ版にそろえる。版の番号が同じ 3 でも本体が違うことがあるので (2026-12-25 に環境変数と日付の読み方などが変わった)、先頭行の `sha256` で見比べる。

### 2.2 `contracts.jsonl` の置き場所と日次の退避

- 置き場所: `<VESTIGIUM_LOGS_DIR または <cwd>/logs>/contracts.jsonl`。ディレクトリが無ければ作る。Vestigium のログとは別のファイルで、`<service_code>/` の下ではない。Portus 内部の契約と、同じプロセスで Portus を使うサービス (Aedilis など) の契約は同じファイルに書く。
- 1 行: `{"time":"<書いた時刻 ISO>","msg":"<種別>","ctx":{"contract":"C-1","id":"...","where":"...","observed_at":"<呼んだ時刻 ISO>","phase":"ok"}}`。種別は `contract observed` (`phase` `ok`)、`contract violated` (`phase` `pre` / `post` と `reason`)、`contract predicate threw` (`reason` `pre predicate threw` / `post predicate threw`)。事前条件の違反があった呼び出しは成功の行を書かない。引数と結果は書かない。
- 日次の退避: 日付の境目は **JST (UTC+9、夏時間なし)**。プロセスごと・ファイルごとに、その日の最初の書き込みでアクティブファイルの更新時刻の JST の日付を見て、今日より前なら `archive/.contracts-<日>.<pid>.<ms>.part` へ改名し (他のプロセスが先に動かしていれば ENOENT で何もしない)、`archive/contracts-<日>.jsonl` へハードリンクする (既にあれば中身を追記する)。その後 `archive/` の `^\.?contracts-(\d{4}-\d{2}-\d{2})(?:\..*)?\.(?:jsonl|part)$` のうち日付が (今日 − 保持日数) より前のものを消す。保持日数は `AUGUR_CONTRACT_LOG_RETENTION_DAYS` (既定 7。0 以上の整数でなければ既定)。ENOENT 以外の失敗 (Windows で他の書き手が開いている間の共有違反など) は次の書き込みで再試行する。`augur contracts report` は `archive/` を読まない。
- 観測の失敗は握りつぶし、観測対象の結果と例外は変えない。

## 3. 上限

| 対象 | 上限 | 超えたとき |
|---|---|---|
| Vestigium の 1 行の `msg` (書き出す行) | 65536 バイト (UTF-8) | 先頭 65504 バイト + `…(truncated N)` |
| サービスコード | 64 バイト | 構築時に `std::invalid_argument` |
| 保持日数 | 0〜3650 | 構築時に `std::invalid_argument` |
| 掃除の間隔 | 0〜3650 日 (ミリ秒) | 構築時に `std::invalid_argument` |
| 失敗の通知 | 失敗が続く間 1 回 | 書かない |
| 待ち行列 (`create_logger` の `async`) | 8192 件 (`AsyncSink`) | 捨てて件数を残す |

`ctx` の大きさには上限を置かない (Node 版と同じ。呼び出し側のコードが入れる値で、外部入力をそのまま入れない)。

`msg` の 64KiB は書き出す行の上限で、メモリの上限ではない。`Logger::log` は `msg` をそのまま `LogRecord` に写し、`AsyncSink` は件数 (8192 件) でだけ積む量を抑える。`ConsoleSink` と `DailyFileSink` は `msg` を切り詰めない。1 件の大きさに上限が無いのは本 PR より前からの Portus のロガーの性質で、本 PR では変えない (DESIGN.md §4.4)。

## 4. テスト

`cpp/tests/vestigium_test.cpp` と `cpp/tests/augur_runtime_test.cpp` (既存のテスト枠 `portus_tests` に登録)。`vestigium_test.cpp` は C++17 で公開ヘッダを読む。`augur_runtime_test.cpp` は libportus と同じ C++23 の `portus_tests_cxx23` (OBJECT ライブラリ) で読む (5. の ODR)。`augur/contract_runtime.hpp` が C++17 で読めることは、どこにもリンクしない `portus_augur_cxx17_check` (`cpp/tests/augur_cxx17_check.cpp`、テンプレートの本体まで実体化させる) のコンパイルで確かめる。`cpp/tests/scoped_env.cpp` (環境変数の差し替え) は本体を .cpp に置き、両方の版の TU から使う。

- サービスコードの小文字化と正規表現 (64/65 バイト、先頭の `-` `_`、パスの区切り、ASCII 以外)
- 切り詰め: 65536 バイトちょうどは変えない、65537 バイト、3 バイト・4 バイトの文字の途中で切れる場合と文字の終わりで切れる場合
- 不正な UTF-8 の置き換え (単独の不正バイト、途中で切れた並び、F0 80 80、冗長な表現、サロゲート、U+10FFFF 超) と、置き換えで伸びた長さでの切り詰め
- 1 行のキー順と値 (Aedilis `runtime.md` §7.6 の例と同じ行)、`ctx` の省略、長い `msg` でも 1 行
- `trace` / `fatal` の名前と解析、`channel` の振り分け
- UTC の日付での書き分け (日本語のディレクトリ)、`Logger` 経由の `trace` / `fatal` とマスク
- 掃除: 今日・境目・期限切れ・`.gz`・月日の繰り上げ・日付でない名前・ディレクトリ・他サービスのディレクトリ、保持日数 0、無いディレクトリ。構築時の掃除が自分のディレクトリに限られること
- 書けない置き場所で投げないこと、不正な設定 (サービスコード・保持日数・掃除の間隔) の `std::invalid_argument`
- 置き場所の優先順位 (`logs_dir`、日本語の `VESTIGIUM_LOGS_DIR`、空白だけなら `<cwd>/logs`)
- 空白の判定が ECMAScript の空白 (U+00A0・U+2028・U+2029・U+FEFF・U+3000・U+2000・U+200A・U+202F・U+205F・U+1680 と ASCII の空白) を含むこと、U+0085・U+180E は空白でないこと (`logs_dir` と環境変数の両方)
- 失敗の通知: 標準エラーを一時ファイルへ向けて (`cpp/tests/stderr_capture.hpp`)、失敗が続く間は 1 回だけ (`mkdir`)、成功を挟んだ後の失敗でまた 1 回 (`open`) 書くこと。ふさいだ置き場所を空けると次の書き込みで開き直して書くこと
- `epoch_ms` が 0 のレコードの `ts` が書いた時点の時刻で、ファイルがその UTC の日付になること
- 掃除の間隔: 0 なら構築時も掃除しない、既定 (1 時間) では構築後に置いた古いファイルが次の書き込みで残る、1 ミリ秒ではたった後の書き込みで消えること
- 途中で切れた行: 改行で終わっていないファイルには改行を 1 回だけ足してから書き、改行で終わっているファイルには足さないこと
- 並行した書き手: 同じコードの `VestigiumSink` 2 つが 2 スレッドから同じファイルへ 20000 バイトの行を 200 行ずつ書き、すべての行が JSON として読めて数がそろうこと
- Augur: 版 3 であること (`ContractSpec::sample`)、JST の日付の境目、観測・違反・述語の例外の行、標本抽出、JST の日次退避と保持日数による削除、Portus 内部の契約 (C-1) が同じファイルに書くこと

テストの実行 (CTest・サニタイザ) は人間の許可を得てから行う (段階 0 の決定)。本 PR ではビルド (MSVC 2026 `/W4`、警告 0) までを確かめた。最初の commit は Revisor Praesidium も通した (変更した 26 単位、指摘 0 件)。レビューの指摘に対応した commit は Praesidium をまだ通していない。`append_handle.cpp` の POSIX の分岐はこの環境 (Windows) ではコンパイルしていない。

## 5. 未決事項

- Augur の実行時 (生成物なので本 PR では直さない) について、Augur のテンプレートへ返す点:
  - `VESTIGIUM_LOGS_DIR` を narrow の `getenv` で読むので、Windows では ANSI コードページを通り、日本語のパスが化ける (Vestigium の出力先はワイド文字で読むので、置き場所が食い違いうる)。
  - 日次退避の鍵と退避の掃除に `path::string()` を使うので、Windows で ANSI コードページに無い文字を含む置き場所では例外になり、退避が行われない (書き込み自体は続く)。
  - `mtime_ms` と `utf8_path` が機能検査マクロで分岐するので、C++17 と C++20 以降の翻訳単位を同じ実行ファイルに混ぜると定義が 2 つになる (ODR 違反。リンカが片方を黙って選ぶ。`mtime_ms` の C++17 の変換は 2 つの時計の現在値の差を使うので、`clock_cast` と結果がわずかに違う)。Portus の中では、このヘッダを読む TU をすべて C++23 にそろえた (libportus と `portus_tests_cxx23`)。C++17 の利用者がこのヘッダを読んで libportus とリンクする危険は、Augur のテンプレートを直すまで受け入れる (DESIGN.md §4.5。利用者の Aedilis・Actio は C++23)。テンプレートでは版ごとに inline namespace へ分けるか、版によらない書き方にする (LUDIARS C++ 規約 §C4.10)。
- `ctx` の文字列の不正な UTF-8 は整形しない (読む側の復号で U+FFFD になる)。
- 空白の判定 (`cpp/src/log/ecmascript_blank.cpp`) は、段階 0 の P1 (ECMAScript の空白 trim) が入ったらそちらへ置き換える。
- ログの 1 件の大きさ (`msg`・`fields`) にメモリの上限が無い (`AsyncSink` は件数だけで抑える)。本 PR より前からの性質で、上限を足すと既存の利用者の出力が変わるので本 PR では足さない (DESIGN.md §4.4)。
