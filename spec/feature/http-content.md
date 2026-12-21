# HTTP の内容部品 (静的配信・Cookie・multipart)

Aedilis の C++ 移行の段階 0 (Portus の P3)。Aedilis 設計の不足 G1 (静的配信)・G7 (Cookie)・G8 (multipart/form-data) を、ルータとサーバの内部を変えずに新しい公開ヘッダとして足す。ルートごとの本文上限・`merge_body` の抑止・HEAD を GET のルートで受ける選択は P2 (HTTP サーバー) の範囲で、ここでは扱わない。

| ヘッダ | 中身 | 呼び出し元 (Aedilis の段階) |
|---|---|---|
| `portus/http_static.hpp` | 配布物の静的配信 (GET/HEAD のルート生成、MIME 表、`Last-Modified`、単一 `Range`) | 段階 1 (骨組みの静的配信)、段階 6 (`/meeting/{id}` の会議ページ) |
| `portus/http_cookie.hpp` | Cookie ヘッダの解析、`Set-Cookie` と削除の組み立て | 段階 3 (`cernere_token`)、段階 6 (会議の session・nonce・端末・Discord 回答者)、段階 7 (`aedilis_meet_oauth`) |
| `portus/http_multipart.hpp` | multipart/form-data の解析 (部分数・ヘッダ部・値長・本文に上限、ファイルは本文内の範囲) | 段階 5 (`POST /api/checkin/gps`) |

公開ヘッダは C++17 で読める。実装 (`src/http/`) は C++23。新しい実行時依存は無い。

## 1. 静的配信

### 目的

Node 版の `serveStatic({ root: './public' })` (`@hono/node-server` 2.1.1) の応答を、「表に書いたものだけが到達可能」の方針のまま再現する。返すファイルを起動時に列挙して固定し、ファイルごとに GET と HEAD の行をルート表に足す。ワイルドカードや未一致時の引き継ぎは使わない。

### API

```cpp
struct StaticFile { std::string path; HeaderList headers; };
struct StaticFilesOptions {
	std::filesystem::path root;
	std::vector<StaticFile> files;
	std::size_t max_file_bytes = 0;	// 必須 (既定なし)
	bool index_at_root = false;
	std::string index_file = "index.html";
	Json meta = Json::object();
};
std::optional<std::string> static_content_type(std::string_view path);
Handler static_file_handler(const StaticFilesOptions& options, const StaticFile& file);
std::vector<RouteDef> static_file_routes(const StaticFilesOptions& options);
```

- `static_file_routes` は `files` の各ファイルに `GET /<path>` と `HEAD /<path>` を作る。`index_at_root` なら `index_file` に `GET /` と `HEAD /` も作る。行の `meta` は `options.meta` (公開の印など)、`note` は `static <path>`。
- `static_file_handler` は 1 ファイルを返すハンドラだけを作る。パス変数付きの独自ルート (UUID を確かめてから `meetings.html` を返す `/meeting/{id}` など) で使う。
- `StaticFile::headers` はその応答に足すヘッダ (`Cache-Control: no-store`、`Referrer-Policy` など)。404 を含むそのハンドラの全応答に付く (Node 版でミドルウェアが先に付けたヘッダが残るのと同じ)。
- ハンドラは要求ごとにディスクを同期で調べて読む (ブロックする)。`HttpServerOptions::worker_threads` を 1 以上にした構成で使う。0 にするとイベントループの上で読むので、読み終わるまで同じループの全接続が止まる (ハンドラ側からサーバの構成は見えないので、拒否はせず呼び出し側の約束とする)。

### 起動時の検査

違反は `std::invalid_argument` (メッセージにファイルの相対パスと理由)。サーバを起動する前に失敗させる。

- `path` は `/` 区切りで、各区切りが空でなく `[A-Za-z0-9._-]` だけ、`.` で始まらず `.` で終わらないこと。これで `..`・`.`・絶対パス・`\`・NUL・`:` (ドライブ・代替データストリーム)・二重の `/`・末尾の `/`・Windows が末尾の `.` を落とす名前を拒否する。区切りに `{` が入らないので、パス変数の行にもならない。
- `root` は `std::filesystem::canonical` で正規化し、ディレクトリであること。`root` 自体はリンク経由でもよい (運用者の設定)。
- `root` から区切りを 1 つずつたどり、途中のディレクトリと本体がシンボリックリンクでないこと。Windows ではジャンクションを含むリパースポイントを全部拒否する (`FILE_ATTRIBUTE_REPARSE_POINT`)。
- 本体が通常ファイルで、`max_file_bytes` 以下であること。`max_file_bytes` は既定を持たず (0)、1 以上を指定しなければ起動時に拒否する。
- 拡張子が MIME 表にあること (下記)。表に無い拡張子は `application/octet-stream` に落とさず、起動時に拒否する。
- 追加ヘッダの名前と値が送れる形 (`is_valid_header_name` / `is_valid_header_value`) で、ハンドラかサーバが付けるもの (`content-type` `last-modified` `content-range` `accept-ranges` `content-length` `connection` `transfer-encoding` `x-request-id`) でないこと。
- `path` の重複、`index_at_root` で `index_file` が `files` に無いこと。

### 要求ごとの動作

ファイルは**要求ごとに読む** (起動時に抱え込まない)。

- 理由: Portus C++ の目的の 1 つは常駐時のメモリで、配布物 (ソースマップを含む) を常に抱える必要が無い。Node 版も要求ごとに読み、画面のビルド (esbuild) の結果は再起動なしで反映される。
- 起動時と同じ検査 (リンク・リパースポイント・通常ファイル・上限) を通ったときだけ、64KiB ずつ読み、読んだ合計が `max_file_bytes` を超えたら打ち切る (検査の後で伸びたファイルも上限で止める)。長さの計算は `lorica::checked_add`。
- 起動後に消えた・リンクやディレクトリに替わった・上限を超えた・読めないファイルは `404 not found.` (text) を返し、`static file unavailable` を warn で記録する (ファイルの相対パスだけ。要求の値は出さない)。Node 版も `stat` できなければ次へ進んで 404 系になる。
- 検査と読み出しの間の差し替え (TOCTOU) は防げない。`root` は運用者が置く配布物で、外部入力ではない前提とする。

応答:

| 要求 | 応答 |
|---|---|
| HEAD | `200`。`Range` は見ない。本文はファイル全体を持たせ、サーバが送らない (Portus のサーバは本文の長さで `content-length` を付け、HEAD では本文を省くため) |
| GET、`Range` 無しか空 | `200`、ファイル全体 |
| GET、`Range` あり | `accept-ranges: bytes` を付け、下の規則で `206` か `416` |

どの応答も `content-type` (MIME 表) と `last-modified` (mtime を `Date.prototype.toUTCString` と同じ形にしたもの) を持つ。`content-length` はサーバが付ける。mtime は Node (libuv) と同じく、Windows は `FILETIME` を、POSIX は `stat` の時刻をそのまま換算する (うるう秒の補正をしない)。ミリ秒未満の端数は切り下げる。Node の `fs.Stats` は `mtimeMs` を `Math.round` してから `Date` にしている版がある (未照合)。その場合は端数が 999.5ms 以上のときだけ 1 秒ずれるので、段階 1 の照合で確かめる。

`Range` (`@hono/node-server` 2.1.1 と同じ):

- 同じ名前の `Range` が複数あれば `", "` でつないだ値を使う (Node の `Headers.get`)。
- `/^(?:bytes=)?(?!-$)(\d*)-(\d*)$/` に合わない値 (複数範囲、`bytes=` 以外の単位、空白入り、`bytes=-`) は `0-` として扱い、全体を `206` で返す。
- `a-b` は `b` をファイル末尾で切り詰める。`a-` は末尾まで。`-n` は末尾 `n` バイト (`n` が長さ以上なら全体)。
- サイズ 0、`-0`、`a` が長さ以上、`a > b` は `416`、`content-range: bytes */<長さ>`、本文なし。
- `206` は `content-range: bytes <a>-<b>/<長さ>`。数字は桁あふれしないよう飽和させて比べる (JS の `Number` と同じ結果になる)。

### MIME 表

hono 4.13 `utils/mime` の表から、Aedilis が配る拡張子だけを写す。拡張子は `/\.([a-zA-Z0-9]+?)$/` で取り、小文字にして引く。

| 拡張子 | Content-Type |
|---|---|
| html | `text/html; charset=utf-8` |
| js | `text/javascript; charset=utf-8` |
| css | `text/css; charset=utf-8` |
| map, json | `application/json` |
| svg | `image/svg+xml; charset=utf-8` |
| ico | `image/x-icon` |
| png | `image/png` |
| webmanifest | `application/manifest+json` |
| txt | `text/plain; charset=utf-8` |

### 上限とメモリ

- 1 要求が持つのはファイル 1 つ分 (`max_file_bytes` 以下) と、`206` のときはその切り出し。HEAD も `Range` (`bytes=0-0` を含む) もファイル全体を読んでから決めるので、応答が小さくてもディスクの読み出しと写しはファイルの大きさに比例する (HEAD の `content-length` を本文の長さから付けるため。Node 版は HEAD を `stat` だけ、`Range` を範囲だけの読み出しで返す)。
- 応答はサーバの送信待ちに写される。送信待ちには接続ごとの上限が無く、書き込みが少しでも進む限り (1 バイトずつ読む相手でも) 抱え続ける。静的配信の経路は認証の前に届くので、最悪は同時接続数 (`max_connections`、既定 1024) × `max_file_bytes` になる (8MiB なら約 8GiB)。このため `max_file_bytes` に既定を置かず、呼び出し側が配る中で最大のファイル (ソースマップ) に合わせて小さく決める。Node 版は上限なし。
- 後続 (P2 の範囲): 接続ごとの送信待ちの上限、または長さだけを持つ HEAD 応答 (本文なしで `content-length` を付ける口)。後者が入れば HEAD と `Range` で全体を読む必要が無くなる。

### Node 版との差 (段階ごとの照合で除外する)

- 返すのは列挙したファイルの GET/HEAD だけ。`public/src/*.ts`、列挙していないファイル、他のメソッド (Node 版は `POST /index.html` も 200) は 404 (設計 D-3)。
- パスの復号は Portus のルータが区切りごとに 1 回だけ厳密に行う (`/app%2Ejs` は一致する)。Node 版の二重復号 (`/%2561pp.js` → `app.js`) はしない。
- `.` で始まる区切り (`.well-known` など) は静的配信にしない (アプリのハンドラで返す)。
- 表に無い拡張子は `application/octet-stream` で返さず、起動時に拒否する。
- HEAD でもファイルを読む (長さを本文から決めるため)。`Range` も全体を読んでから切り出す。

## 2. Cookie

### 目的

Node 版が使う `hono/cookie` 4.13.5 (`getCookie` / `setCookie` / `deleteCookie`) と同じ値を読み書きする。名前・値の検査は Aedilis 側の正規表現 (会議の `<uuid>.<secret>` など) が続けて行う。

### 解析 (`parse_cookies` / `get_cookie`)

- `Headers` を受ける版は、要求の `cookie` ヘッダが複数あれば `"; "` でつないでから読む (`@hono/node-server` の `RequestHeaders` と同じ)。
  - 注: Aedilis の領域仕様 `meetings-session.md` §2.4 は「同名ヘッダが複数ある場合は値を `, ` で連結」(undici `Headers.get`) と書いているが、cookie については誤り。`@hono/node-server` 2.1.1 は HTTP/1 では Node の `incoming.headers` (Node は cookie を `; ` で連結する) を読み、生ヘッダから組み立てる経路でも cookie だけ `; ` でつなぐ。undici の `HeadersList` も cookie は `; ` で連結する。ここでは `; ` を正とし、段階 6 の照合で `, ` との違いを回帰として扱わない (領域仕様の訂正は Aedilis 側で行う)。
- `;` で区切り、`=` の無い区切りは捨てる。名前と値は前後の空白とタブだけを除く。
- 名前は `[!#-:<>-[\]-~]+`、値は両端の `"` を 1 組外した後に `[ !#-:<-[\]-~]*` のものだけを採る。`"` 1 文字は空の値になる (JS の `slice(1, -1)`)。非 ASCII のバイトはどちらにも入らない。
- 同じ名前は**最初に採れた出現**が勝つ。値が不正で捨てた出現は数えない (後の有効な出現を採る)。
- 値に `%` があれば `decodeURIComponent` (Portus の `percent_decode_strict`) で復号し、失敗したら `%XX` の連なりごとに復号を試し、失敗した連なりはそのまま残す (hono の `tryDecode`)。
- `get_cookie` は名前が部分文字列としても無ければ読まない。空の名前は常に無し。結果は `parse_cookies` からその名前を引いたものと同じ。
- 上限: 入力は要求ヘッダ (既定 16KiB・100 行) の内側で、結果の大きさもそれに縛られる。

### 組み立て (`set_cookie_header` / `delete_cookie_header`)

- `<name>=<encodeURIComponent(value)>` に、`Max-Age`、`Domain`、`Path`、`HttpOnly`、`Secure`、`SameSite` の順で属性を付ける (hono `serialize` の順)。
- `Expires`・`Priority`・`Partitioned` は持たない。呼び出し元の Aedilis はどれも使わない (`meetings-session.md` §2.4「`Domain`・`Expires` は使わない」、`meet.md` の `aedilis_meet_oauth` も `Max-Age` だけ)。Portus の「使われていない機能を足さない」に従い、要る呼び出し元が出たらテストと一緒に足す。
- `SetCookieOptions::path` の既定は `/` (hono の `setCookie` と同じ)。空なら `Path` を出さない。`max_age` が負なら出さない。`SameSite` は `Strict` / `Lax` / `None`。
- `delete_cookie_header` は値を空、`Max-Age=0` にした同じ属性列 (hono の `deleteCookie`)。
- `Set-Cookie` は 1 Cookie につき 1 ヘッダとして `Reply::headers` に追加する (連結しない)。

違反は `std::invalid_argument` (hono も例外を投げる):

- 名前が RFC 7230 の token (`[A-Za-z0-9!#$%&'*+.^_`|~-]+`) でない (`;` CR LF `=` 空白を含む名前を拒否する)。
- 値が UTF-8 でない (JS の `encodeURIComponent` が孤立サロゲートで投げるのに当たる)。値の `;` CR LF は符号化されるので、そのまま出ることは無い。
- `__Secure-` で `secure` が無い。`__Host-` で `secure` が無い・`path` が `/` でない・`domain` がある。
- `domain`・`path` に `;` か制御文字 (CR LF を含む) がある (hono は `;` CR LF だけを見る。他の制御文字も応答の分割を防ぐため止める)。
- `max_age` が 34560000 (400 日) を超える。

Aedilis が出す形の例:

```
__Host-aedilis_login_nonce=<nonce>; Max-Age=300; Path=/; HttpOnly; Secure; SameSite=Strict
__Host-aedilis_meeting_session=; Max-Age=0; Path=/; HttpOnly; Secure; SameSite=Strict
aedilis_meeting_device=<uuid>.<secret>; Max-Age=15552000; Path=/api/meetings; HttpOnly; Secure; SameSite=Lax
aedilis_meet_oauth=<state>; Max-Age=600; Path=/api/meet/oauth; HttpOnly; Secure; SameSite=Lax
```

## 3. multipart/form-data

### 目的

Node 版 `c.req.parseBody()` (Hono 4.13.5 → undici の `formData()`) が返す欄とファイルを、確保の前に上限と予算を確かめながら取り出す。写真は本文の中の範囲で返し、写さない (保存もログ出力もしない Aedilis の段階 5 の要件)。

### API

```cpp
struct MultipartLimits {
	std::size_t max_body_bytes = 1024 * 1024;
	std::size_t max_parts = 16;
	std::size_t max_part_header_bytes = 8 * 1024;
	std::size_t max_field_bytes = 64 * 1024;
	std::size_t max_file_bytes = 1024 * 1024;
};
struct MultipartFile { std::string name, filename, content_type; std::size_t offset, length; };
struct MultipartForm {
	std::map<std::string, std::string> fields;
	std::map<std::string, MultipartFile> files;
};
MultipartResult parse_multipart_form_data(std::string_view content_type, std::string_view body,
	const MultipartLimits& limits, lorica::input_budget& budget);
```

- `MultipartResult::status` が `ok` のときだけ `form` に中身がある。失敗時の `form` は空。
- ファイルの中身は `body.substr(offset, length)`。`body` (`RequestContext::body`) より長く使わない。
- 同じ名前は種類をまたいで**後勝ち** (Hono の `form[key] = value`)。1 つの名前は `fields` と `files` のどちらか一方にだけ在る。
- 名前・値・`filename` は本文のバイト列のまま返す。WHATWG の UTF-8 復号 (U+FFFD への置換) は呼び出し側で行う (P1 の UTF-8 復号を使う)。名前と `filename` の `%0A` `%0D` `%22` (大小無視) は LF・CR・`"` に戻す (WHATWG の multipart/form-data の名前の規則)。
- ファイルの `content_type` は `File.type` と同じ正規化: 部分に `Content-Type` が無ければ `text/plain`、U+0020〜U+007E 以外を含めば空、他は小文字にした値。Aedilis はこれを `image/jpeg` / `image/heic` と完全一致で比べる。

### 解析の規則

- `Content-Type` は WHATWG の MIME 型の解析で読む。essence が `multipart/form-data` でなければ (`application/x-www-form-urlencoded` を含む) `not_multipart`。引数名は小文字にし、`boundary` は最初に現れた有効なものを使う (引用符の値は `\` の逃がしを解く)。
- `boundary` は 1〜70 バイトの RFC 2046 bchars (`[0-9A-Za-z'()+_,-./:=? ]`、末尾は空白以外)。外れたら `invalid_boundary`。
- 本文は `lorica::byte_view::make` で `max_body_bytes` 以下を確かめる (`body_too_large`)。
- 本文の先頭に置けるのは CRLF の並びだけで、その直後が最初の区切り `--<boundary>` (undici の `multipartFormDataParser` と同じ)。前置き (preamble) があれば `malformed`。
- 区切りの直後が `--` なら終わり。その後ろに置けるのも CRLF の並びだけで、後置き (epilogue) があれば `malformed`。区切りの直後が `--` でも CRLF でもなければ `malformed`。
- 部分のヘッダ部は空行までを `max_part_header_bytes` の内側で探す (`header_too_large`)。各行は CRLF で終わり、行内の CR か LF、`:` の無い行、token でない名前は `malformed`。
- ヘッダ名は大小を見ない。`:` の後の空白とタブは読み飛ばす。知らないヘッダは読み飛ばす。
- `Content-Disposition` は必須。値は undici (WHATWG の multipart/form-data の解析の草案) と同じく、バイト列のまま `form-data; name="` で始まり、name の閉じの `"` の直後に続けてよいのは `; filename="..."` だけ。行に何か残れば `malformed` (他の属性、属性の順の入れ替え、`;` の後の空白の違い、大文字の `FORM-DATA`・`NAME`、引用符なしの値、行末の空白)。引用符の中身は次の `"` まで (`\` の逃がしは無い)。`name*` `filename*` の拡張表記も `malformed`。2 つあれば後のものが効く。
- `Content-Transfer-Encoding` は最後に現れた値 (末尾の空白を除く) がちょうど `base64` なら `malformed` (undici は復号するが、ここでは本文を写さず範囲で返すため受けない)。他の値 (`binary`、`quoted-printable`、大文字の `BASE64` など) は undici と同じく本文のまま使う。
- 中身は次の `CRLF--<boundary>` の手前まで。見つからなければ `malformed`。探索は CR の位置だけを候補にして前から比べ、一致した分は飛ばして進む。区切りは 2 バイト目以降に CR を含まない (bchars に CR は無い) ので、本文の長さに比例する手間で終わる。Boyer–Moore–Horspool は相手が選ぶ boundary (70 バイトの同じ文字) と本文で 本文長 × 区切り長 になるので使わない。
- `filename` 属性があればファイル、無ければ文字欄。文字欄は `max_field_bytes` (`field_too_large`)、ファイルは `max_file_bytes` (`file_too_large`) 以下。部分の数は `max_parts` 以下 (`too_many_parts`)。

### 予算 (`lorica::input_budget`)

1 部分ごとに、文字列を作る前に `consume(バイト数, 1, 確保回数)` を計上する。足りなければ `budget_exhausted`。計上は返金しない (後勝ちで捨てた値も数えたまま)。

| 部分 | バイト数 | 要素 | 確保回数 |
|---|---|---|---|
| 文字欄 | 名前 + 値 | 1 | 3 (名前・値・表の節) |
| ファイル | 名前 × 2 + `filename` + max(`Content-Type`, 10) | 1 | 5 (表のキー・`name`・`filename`・`content_type`・表の節) |

ファイルの中身は写さないので計上しない (本文の大きさは `max_body_bytes` とサーバの本文上限で縛る)。

### 失敗の扱い

| `MultipartStatus` | 意味 |
|---|---|
| `not_multipart` | Content-Type が multipart/form-data でない (解析できない場合も含む) |
| `invalid_boundary` | boundary が無い・空・70 バイト超・bchars 以外・末尾が空白 |
| `malformed` | 区切り・ヘッダ部・`Content-Disposition` が undici の受ける形でない (前置き・後置きを含む)、`base64` の符号化 |
| `too_many_parts` / `header_too_large` / `field_too_large` / `file_too_large` / `body_too_large` | 各上限を超えた |
| `budget_exhausted` | 予算が足りない |

Aedilis の GPS 経路 (段階 5) が渡す値:

| `MultipartLimits` | 値 | 理由 |
|---|---|---|
| `max_body_bytes` | 10,551,296 | P2 のルートごとの本文上限と同じ値 (Node 版の `bodyLimit`)。既定の 1MiB のままだと、Node 版が受ける 1MiB〜約 10MiB の写真をすべて拒否してしまう |
| `max_file_bytes` | 10,551,296 | 写真の大きさの検査 (`photo_invalid`) は Node 版と同じく欄の検査の後に行うため。10,485,760 の判定は呼び出し側で行う |
| `max_parts` / `max_part_header_bytes` / `max_field_bytes` | 16 / 8KiB / 64KiB | Aedilis の `checkin.md` §10.4 の推奨値 |

状態から応答への対応:

- `body_too_large` → `413 {"error":"photo_invalid"}` (Node 版で本文が `bodyLimit` を超えたときと同じ)。`max_body_bytes` をルートの本文上限と同じ値にすれば、サーバが先に 413 を返すので届かない。
- 他の `ok` 以外はすべて `400 {"error":"invalid_input"}` (Node 版で `parseBody` が例外になる場合と、`application/x-www-form-urlencoded` などでファイル欄が無い場合に当たる)。`too_many_parts`・`header_too_large`・`field_too_large`・`budget_exhausted` は Portus が足した上限で、Node 版には無い (段階 5 の照合で除外する)。

### undici との差 (段階 5 の照合で除外する)

- boundary を 1〜70 バイトの bchars に限る (undici は形を問わない)。
- 中身の終わりを `CRLF--<boundary>` で探す (undici は boundary の文字列だけを探し、手前の 4 バイトを捨てる)。boundary が中身に現れる不正な本文の扱いが違い得る。
- 区切り行の後の CRLF とヘッダ行の CRLF を厳密に求める。`filename*` と base64 を受けない。
- `Content-Disposition` は WHATWG の草案どおり `; filename="` だけを filename として読む。undici は版によって `filename*=` や `filename=` の後の空白を読むものがあるので、段階 5 で使う Node の undici と照合する。
- 名前・値の UTF-8 置換は呼び出し側。名前が `[]` で終わる欄を配列にしない (Aedilis の欄名は該当しない)。

## 4. ビルドへの影響

- `portus/http_multipart.hpp` が `lorica::input_budget` を受けるため、`Lorica::boundary` (ヘッダのみ) を `portus` の PUBLIC 依存にした。利用側は Lorica のパッケージを見つけられる必要がある (Aedilis・Actio は既に `find_package(Lorica)` している)。
- 新しいソースは `src/http/` の `http_date` `cookie_parse` `cookie_serialize` `multipart_type` `multipart_headers` `multipart` `static_mime` `static_path` `static_range` `static_file_access` `static_files`。ルータ (`router.cpp`) とサーバ (`server.cpp`) は変えていない。

## 5. テスト

`cpp/tests/` の 3 ファイルを `portus_tests` に登録した。CTest の実行は人間の許可を待っている (コンパイルだけ確認済み)。

- `http_cookie_test.cpp`: 区切りと空白、最初の有効な出現が勝つこと、引用符と文字種、`%` 復号と `tryDecode` の部分復号、`Headers` の連結、Aedilis が出す `Set-Cookie` の完全一致 (nonce・session 削除・端末 Cookie)、属性順と `encodeURIComponent`、接頭辞・属性・Max-Age の拒否、`toUTCString` 形の日付 (2015-10-21、うるう日、9999 年、負の時刻、紀元前)。
- `http_multipart_test.cpp`: GPS フォーム (NUL・CRLF・区切りの一部を含む写真の範囲)、種類をまたぐ後勝ち、WHATWG の Content-Type 解析 (大小・引用符・逃がし・最初の boundary)、`not_multipart`・`invalid_boundary`、前後の CRLF の読み飛ばしと前置き・後置き・壊れた区切りの拒否、`Content-Disposition` の完全一致 (大小・空白・属性・順・行末)、`Content-Transfer-Encoding` (`base64` だけ拒否、後勝ち)、ヘッダ部の各拒否、`%22` `%0A` `%0D` の復号と `File.type` の正規化、各上限、予算の計上量と不足、70 バイトの boundary で全部が同じ文字の本文・区切りの 1 バイト手前の候補を並べた本文・CR だけの本文 (探索が本文長に比例することを、状態だけで確かめる)。
- `http_static_test.cpp`: MIME 表、ルート表 (GET/HEAD、`/`、復号後の一致、不一致)、GET・HEAD・追加ヘッダ・`Last-Modified` の完全一致 (mtime を 2015-10-21T07:28:00Z に置く。Windows は `SystemTimeToFileTime` で作り、実装の換算定数と独立に確かめる)、Range の 15 例と重複ヘッダ・空ファイル、起動時の拒否 (パスの規則、無い・ディレクトリ・上限超過・表に無い拡張子、重複、index、追加ヘッダ、root、`max_file_bytes` の指定なし)、シンボリックリンク (作れる環境のみ)、起動後の変更 (反映・削除・上限超過・ディレクトリやリンクへの差し替えで 404)、`/meeting/{id}` からの利用。
