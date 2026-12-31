# JSON の出力を JSON.stringify にそろえ、解析に上限を渡す

Aedilis の C++ 移行・段階 0 の P4 (Aedilis `spec/feature/cpp-migration/stage0-portus.md` の D-2、`lib-portus.md` の G14、`lib-lorica.md` の P-4)。

## 目的

- Portus は Node サーバー部品の移植であり、C++ 版の `Json::dump` を JavaScript の `JSON.stringify` と同じ文字列にする (D-2)。Node 版から移すサービスが、応答と、文字列として保存する JSON (Aedilis の `checkin_event_summary.counts_json` など) を Node 版と同じバイト列で作れるようにする。
- 外部から来る JSON を、本文の長さ・値の数・深さ・Lorica の `input_budget` で上限を課して解析できるようにする (DESIGN.md §4.4)。従来の `Json::parse(text, max_depth)` は深さしか受けず、呼び出し側は最悪値を解析の前にまとめて計上するしかなかった。
- JS の文字列は UTF-16 で、`JSON.parse` は対にならないサロゲートを残し、`JSON.stringify` は `\udxxx` で出し直す。これを選んで再現できるようにし、保存する JSON 文字列 (`counts_json`、会議の `snapshot_json` など) を Node 版と同じバイト列にする。

## API (`portus/json.hpp`)

```cpp
namespace lorica { class input_budget; }	//予算を渡す呼び出し側が <lorica/input_budget.hpp> を読み込む

namespace portus {
class JsonError : public std::runtime_error { ... };

enum class JsonLimit { bytes, values, depth, budget };	//掛かった上限
class JsonLimitError : public JsonError {	//上限に掛かった失敗
public:
	JsonLimitError(JsonLimit limit, const std::string& message);
	JsonLimit limit() const noexcept;
};

inline constexpr std::size_t kJsonDefaultMaxDepth = 64;

enum class JsonLoneSurrogate { replace, keep };	//対にならないサロゲートを U+FFFD にするか、WTF-8 で残すか

struct JsonParseLimits {
	std::size_t max_bytes = SIZE_MAX;		//本文の長さ
	std::size_t max_values = SIZE_MAX;		//値の総数
	std::size_t max_depth = kJsonDefaultMaxDepth;	//根を 0 とする深さ
	lorica::input_budget* budget = nullptr;	//任意
	JsonLoneSurrogate lone_surrogates = JsonLoneSurrogate::replace;
};

class Json {
	std::string dump() const;	//JSON.stringify と同じ
	static Json parse(std::string_view text, std::size_t max_depth = kJsonDefaultMaxDepth);	//従来どおり
	static Json parse(std::string_view text, const JsonParseLimits& limits);
	static Json parse(std::string_view text, std::initializer_list<std::size_t>) = delete;	//波括弧の取り違えを止める
};
std::string json_quote(std::string_view s);	//JSON.stringify と同じエスケープ
}
```

- 公開ヘッダは C++17 のまま読める。Lorica は前方宣言だけで、ヘッダを読み込まない (Portus は `Lorica::boundary` を `PRIVATE` でリンクする)。
- 波括弧で渡す第 2 引数はコンパイルできない。`Json::parse(text, {})` と `Json::parse(text, {131072})` は、そのままでは深さの多重定義を選ぶ (`{}`・`{n}` から `std::size_t` への変換は恒等・標準変換で、集成体の `JsonParseLimits` への変換はユーザー定義変換なので負ける)。前者は深さ 0 で全てのオブジェクトを断り、後者は深さ 131072 で長さの上限が無く、深い入れ子でスタックを食い潰す。削除した `std::initializer_list<std::size_t>` の多重定義は `{}`・`{n}`・`{a, b, c}` のどれにも最も良く合うので、これらはコンパイルの誤りになる。上限は `JsonParseLimits` の変数か、型名付き (`JsonParseLimits{131072}`、C++20 なら `{.max_bytes = 131072}`) で渡す。従来の `Json::parse(text, 32)` はそのまま使える。

## 出力の規則

### 数値 (ECMA-262 `Number::toString`)

`std::to_chars` の最短の往復表記 (桁数が最小、並べば値に最も近いもの、それでも並べば偶数) から数字列 `d1…dk` と指数 `n` (値 = 0.d1…dk × 10^n) を取り、ECMAScript の規則で並べる。2^53 未満の整数は 10 進の全桁をそのまま出す (最短の往復表記と同じ数字列になる)。

| 条件 | 形 | 例 |
|---|---|---|
| NaN・±Infinity | `null` | |
| ±0 | `0` | `-0` → `0` |
| k ≤ n ≤ 21 | 数字列の後ろに n−k 個の 0 | `1e20` → `100000000000000000000`、`2^64` → `18446744073709552000` |
| 0 < n ≤ 21 | 先頭 n 桁、`.`、残り | `35.6812`、`0.1 + 0.2` → `0.30000000000000004` |
| −6 < n ≤ 0 | `0.`、−n 個の 0、数字列 | `1e-6` → `0.000001` |
| それ以外 | 1 桁 (残りがあれば `.` と残り)、`e`、符号、n−1 の絶対値 | `1e21` → `1e+21`、`1.5e-7` → `1.5e-7`、`5e-324` |

従来は 2^53 未満の整数を `%lld`、それ以外を `%.17g` で出していた (`0.1` → `0.10000000000000001`、`1e20` → `1e+20`、`1e-7` → `1e-07`)。

### 文字列

| 文字 | 出力 |
|---|---|
| `"` `\` | `\"` `\\` |
| U+0008 U+000C U+000A U+000D U+0009 | `\b` `\f` `\n` `\r` `\t` |
| 他の U+0000〜U+001F | `\u00xx` (16 進は小文字) |
| U+007F、非 ASCII (U+2028・U+2029 を含む)、`/` | そのまま |
| WTF-8 で書いたサロゲート (`ED A0 80`〜`ED BF BF`) の単独 | `\udxxx` (16 進は小文字) |
| WTF-8 の高位の直後に WTF-8 の低位 | 2 つが表す 1 文字を UTF-8 の 4 バイトで (JS で 2 つの文字列をつないだのと同じ) |

従来は U+0008・U+000C を `\u0008`・`\u000c`、U+007F を `\u007f` にしていた。`ED A0`〜`BF` で始まる 3 バイトは妥当な UTF-8 には現れないので、サロゲートの規則は妥当な UTF-8 の出力を変えない (従来は不正なバイト列としてそのまま出していた)。

### オブジェクトのキーの順

Portus の `Json` はオブジェクトを `std::vector<Member>` で持ち、書いた順を保つ (変更前に確認済み)。JS のオブジェクトは配列添字の形のキーを数値の昇順に先に並べ、残りを書いた順に並べる (ECMA-262 `OrdinaryOwnPropertyKeys`)。これにそろえるため、`dump` だけが次の順で出す。

- 配列添字: `"0"`〜`"4294967294"` の正規の 10 進表記 (先頭の 0・符号・空白・小数点なし)。`"4294967295"`・`"01"`・`"-1"`・`"1.5"`・`""` は普通のキー
- `members()`・`find`・`set` は書いた順のまま。並べ替えた表を作るのは添字の形のキーがあるオブジェクトだけ
- `parse` で同じキーが重複したときは、最初の位置に最後の値を置く (従来どおり。`JSON.parse` と同じ)
- 重複を見つける索引は、メンバーの位置を (キーのハッシュ, キー) の順に並べた木 (`std::set`) にした。従来の `std::unordered_map<std::string, ...>` は種の無い `std::hash` で、MSVC は FNV-1a の下位ビットで段を選ぶため、下位ビットの衝突するキーを並べた本文で 1 個のオブジェクトの解析が 2 乗時間になり得た (コードからの見積もりで、1 MiB の本文に約 9.5 万個のキー)。木はキー 1 個あたり O(log n) 回の比較で、キーを写さない。ハッシュを節に持つので、たいていの比較はメンバーのキーを読まずに済み、ハッシュが衝突するキーだけキーどうしを比べる (衝突を狙っても O(log n) 回のまま)。`parse_query_string` の索引 (`src/http/body.cpp`) も同じ組み立て (`src/core/json_object_builder.*`) に替え、`merge_body` は書き込む先のキーを並べた位置の表 (`std::stable_sort`) を二分探索する。どちらも結果は変わらない

### 数値の解析

数値の字句は文法を確かめた後、写さずに `std::from_chars` で最も近い `double` にする (`src/core/json_number_read.cpp`。浮動小数の `from_chars` を持たない macOS だけは、`src/core/read_float.cpp` が字句を写し、"C" ロケールの `strtod_l` で読む)。従来の `strtod` は字句を `std::string` に写し (予算に計上されない確保)、C のロケールの小数点に従っていた (小数点が `,` のロケールでは `1.5` を `1` と読み、`dump` との往復が壊れる)。

- 範囲外は `JSON.parse` と同じく、絶対値が大きすぎれば ±Infinity、小さすぎれば ±0。`from_chars` は範囲外のとき値を書かないので、最初の 0 でない桁の位と指数の和の符号で方向を決める (指数は飽和させて読むので `1e99999999999999999999` も Infinity)
- 非正規化数 (`5e-324` など) は 0 にしない

### 対にならないサロゲート

`JSON.parse('"\\ud800x"')` は符号単位 U+D800 を残し、`JSON.stringify` はそれを `"\ud800x"` に戻す。`Json` は文字列を UTF-8 で持つので、`JsonParseLimits::lone_surrogates` で扱いを選ぶ。

| 値 | 解析 (`\ud800` が単独のとき) | 出力 |
|---|---|---|
| `replace` (既定) | U+FFFD (`EF BF BD`)。結果は妥当な UTF-8 | U+FFFD をそのまま |
| `keep` | WTF-8 の 3 バイト (`ED A0 80`)。U+D800〜U+DFFF を普通の 3 バイトの形で書いたもの | `\ud800` |

- 高位の直後に低位が並べば、どちらの値でも 1 文字 (4 バイト) にする。高位の後ろが低位でなければ、後ろのエスケープは読み戻して普通に解釈する (`"\ud800\u0041"` は単独の高位と `A`)。低位の後ろの高位は対にしない
- 既定を `replace` に保つので、既存の利用者 (`merge_body`、`fetch_json` など) の結果は変わらない
- `keep` の文字列は妥当な UTF-8 ではない。DB の text 列など UTF-8 として渡す先には、呼び出し側で置き換えてから渡す (Node の `pg` は `Buffer.from(s, 'utf8')` でサロゲート 1 個を U+FFFD 1 個にする)。`dump`・`json_quote` で JSON 文字列にした値は ASCII のエスケープなので、そのまま保存できる
- 解析は入力の UTF-8 の妥当性を見ない。本文の生のバイト列に WTF-8 の並びがあれば、そのまま文字列に入り、出力で `\udxxx` になる。Node と同じ結果にするには、解析の前に WHATWG の UTF-8 復号 (不正なバイト列を U+FFFD、段階 0 の P1) を通す

### `JSON.stringify` と残る差

- サロゲート以外の不正な UTF-8 のバイト列はそのまま出す (JS の文字列は UTF-16 で、常に妥当な JSON になる)。外から来た文字列は WHATWG の UTF-8 復号を通してから入れる
- ログの JSON Lines (`format_json`) は固定の項目の後ろに `fields` を書いた順で並べる。`fields` の値の中は `dump` と同じ形になる

## 解析の上限

`Json::parse(text, limits)` は次の上限を見る。どれかに掛かると `JsonLimitError` (`JsonError` の派生) を投げ、`limit()` で掛かった上限を返す。構文の誤りは従来どおり `JsonError`。文言はどちらも `invalid json: <理由> at <位置>`。呼び出し側は文言ではなく `limit()` で応答を振り分ける。

| 上限 | 数え方 | `limit()` | 理由の文言 |
|---|---|---|---|
| `max_bytes` | `text.size()`。解析の前に長さだけで判定する (位置は `max_bytes`) | `JsonLimit::bytes` | `too large` |
| `max_values` | null・真偽値・数値・文字列・配列・オブジェクトを 1 個ずつ。キーは数えない (`[1,2,3]` は 4 個) | `JsonLimit::values` | `too many values` |
| `max_depth` | 根を 0 とする絶対値。`[[1]]` の `1` は深さ 2 | `JsonLimit::depth` | `too deep` |
| `budget` | 下の表の量を確保の前に `consume` する | `JsonLimit::budget` | `budget exhausted` |
| `budget` の深さ | `permits_depth(depth)` を `max_depth` と両方見る | `JsonLimit::depth` | `too deep` |

- 従来の `Json::parse(text, max_depth)` は `max_depth` だけを指定した `JsonParseLimits` と同じ。深さの超過は `JsonLimitError` になるが、`JsonError` の `catch` で従来どおり受けられる
- 本文 (`text`) は呼び出し側の持ち物なので予算に計上しない
- 上限に掛かった時点で例外を投げ、それまでに作った値は捨てる。予算は返らない (Lorica の仕様)
- 失敗の順序: `max_bytes` は構文より先に見る。他の上限は読み進めながら見るので、上限に掛かる位置より後ろの構文の誤りは報告されず `JsonLimitError` になる (`[1,2,3` に値 3 個の上限なら `too many values`)。値の先頭に置けない文字 (`[1,]` の `]` など) は値を数える前に構文の誤りにする。文字列の長さの見積もりは生の制御文字で止めるので、制御文字を含む壊れた文字列は予算切れではなく構文の誤りになる

### 予算への計上

`input_budget` は確保を観測せず、申告を数える。`Json::parse` は次の量を、その確保の前に申告する。計上の合計は解析が確保する量の上限になる (置き場を広げるたびに新しい置き場の全体を計上し、古い置き場の分を返さないので、広げる最中に新旧の置き場が両方ある瞬間も収まる)。

| 対象 | bytes | elements | allocations |
|---|---|---|---|
| 値 1 個 | 0 (置き場は入れ物の行で数える。根の `Json` は呼び出し側の物) | 1 | 0 |
| 文字列 (値・キー) の中身 | 引用符の間の元の長さ + 16。元の長さはエスケープを復号すると短くなるので復号後の長さの上限、16 は `reserve` の終端と切り上げ。閉じていなければ、閉じる引用符か生の制御文字の手前まで | 0 | 1 |
| 配列・オブジェクトの置き場を広げる | 広げた後の個数 × 1 個の大きさ (配列は `sizeof(Json)`、オブジェクトは `sizeof(Json::Member)`)。満杯になるたびに 1 → 2 → 4 … と倍にし、`reserve` で広げる | 0 | 1 |
| オブジェクトの索引 (`std::set`) | `4 × sizeof(void*) + 2 × sizeof(std::size_t)` (MSVC は空でも番兵の節を確保する) | 0 | 1 |
| オブジェクトのキー 1 個 (重複でないもの) | 索引の節 `4 × sizeof(void*) + 2 × sizeof(std::size_t)` (ポインタ 3 本・色・キーのハッシュ・位置) | 0 | 1 |

例 (x64): `{"ab":"c"}` は bytes `40 + (2 + 16) + (1 + 16) + sizeof(Json::Member) + 40`、elements 2、allocations 5。`[1,true,null]` は bytes `(1 + 2 + 4) × sizeof(Json)`、elements 4、allocations 3。

- 置き場を自分で倍に広げるので、計上の量は標準ライブラリの伸ばし方 (MSVC の 1.5 倍、libstdc++ の 2 倍) に依らない
- 含めないもの: ヒープの管理領域 (確保 1 回ごとの見出し。allocations の数から見積もる)、MSVC のデバッグ版の反復子検査の確保、解析中にスタックに置く一時の `Json`
- 予算を渡したときだけ、文字列を読む前に閉じる引用符まで走査して長さを測る (予算が無ければ従来どおり 1 回で読む)
- 長さの和と積は `lorica::checked_add`・`lorica::checked_multiply` で求め、溢れたら `budget exhausted`
- Lorica の API 文書 (lib-lorica.md 5 章) の例は、`Json::parse` が予算を見られない前提で、本文から作り得る最大量 (`json_value_cost` × 値の数) を解析の前にまとめて計上していた。`budget` を渡せばこの事前計上は要らない

## 既存の利用者への影響

| 利用者 | 変化 |
|---|---|
| `json()` の応答、`Reply(const Json&)` | 上の出力の規則になる (D-2) |
| `fetch_json` の本文、AI クライアント (OpenAI・Anthropic・Gemini・Notion) | 呼び出し側の `Json` の小数が最短表記になる (`0.7` は従来 `0.69999999999999996`)。どちらも妥当な JSON |
| Web Push の VAPID JWT | `exp` は 2^53 未満の整数なので変わらない |
| AWS (SigV4・S3・認証情報) | JSON を出さない。IMDS 応答の解析は従来どおり |
| ログの JSON Lines | `fields` の小数が最短表記、U+0008・U+000C が `\b`・`\f`、U+007F がそのまま (妥当な JSON・1 行のまま)。WTF-8 のサロゲートの並びは `\udxxx` |
| ログの人が読む形式 | 制御文字の見せ方は `\b`・`\f` に変わる。U+007F は従来どおり `\u007f` で見せる (`format.cpp` でエスケープを足す) |
| `merge_body`・`parse_query_string` | 結果は変化なし (`Json::parse(text)` の既定のまま)。キーの索引を木に替え、衝突を狙ったキーで 2 乗時間にならない |
| `Json::parse` の数値 | 値は変化なし。ロケールに依らなくなった |

## 呼び出し元 (Aedilis)

- 段階 1 以降: 全ての JSON 応答。施設の座標・`gps_checkin_photo.distance_m` などの `float8` 列を Node 版と同じ表記で返す (G14)
- 段階 3: PASETO の payload の解析。復号後の長さと要素数を予算に計上し、深さは 16 程度 (auth.md)
- 段階 5: `counts_json` を `JSON.stringify(counts)` とバイト単位で同じにする (checkin.md 7.12。配列添字の形のキーの先出しと、`lone_surrogates = keep` でキーの対にならないサロゲートを `\udxxx` に戻すことを含む)。JSON 本文の解析に予算を渡す
- 段階 6: 会議 API の本文 (131072 バイト)。保存値 (`answers_json`・`snapshot_json` など) と応答の孤立サロゲートは `keep` で `\udxxx` に戻す (meetings-core.md 7.7)
- 応答の振り分け (段階 5・6、予約 API): 本文の大きさの超過だけを 413 にする。呼び出し側の `byte_view` の長さの確認か、`JsonLimitError::limit() == JsonLimit::bytes`。`JsonLimit::values`・`depth`・`budget` と構文の誤り (`JsonError`) は 400 (会議 API は `入力形式が不正です`、meetings-core.md §10.5-13。予約 API は `{"error":"bad_json"}`、reservation.md §10.4)。上限の失敗は構文の誤りより先に出ることがあるので、413 を `JsonLimitError` 全体に写さない

## テスト

`cpp/tests/json_test.cpp` (`portus_tests` に登録。`Lorica::boundary` をテストにリンクする)

- `json_number_ecmascript`: Node (V8) の `JSON.stringify` の結果と突き合わせる 37 件 (`-0`、`0.1 + 0.2`、2^53・2^63・2^64、`1e20`・`1e21`、`1e-6`・`1e-7`、最小の非正規化数、最大値、`float` の `0.1` など)、NaN・±Infinity、外向きの本文の例
- `json_number_roundtrip`: 固定の種による 2 万個の double で、出力を解析すると同じ値に戻ること、指数形の境目 (1e-6 以上 1e21 未満は指数なし)、指数の符号と先頭 0 なし、小数の末尾 0 なし
- `json_string_escape`: 1 文字エスケープ、他の制御文字の小文字 16 進、U+007F・非 ASCII・U+2028 の素通し、解析して出し直した形
- `json_key_order`: 配列添字の判定の境目 (`4294967294`・`4294967295`・`01`・`-1`・`1.5`・空文字・空白)、数値の昇順、重複キー、入れ子、`members()` は書いた順
- `json_parse_limits`: 各上限のちょうど・超過、文言と位置、`limit()` の理由、`JsonLimitError` と `JsonError` の区別、長さを構文より先に見ること、値の先頭に置けない文字を数える前に断ること、従来の多重定義
- `json_parse_overloads`: 波括弧の `{}`・`{n}`・`{a, b, c}` がコンパイルできないこと (ファイル先頭の `static_assert`)、深さ・`JsonParseLimits` の変数・型名付きの形は使えて上限が効くこと
- `json_parse_budget`: 計上の量 (bytes・elements・allocations) のちょうどと 1 不足、エスケープ、索引の番兵と節、重複キー、置き場の倍の伸長 (1・2・4・8)、確保を数えない値、要素数・深さ・大きな文字列の拒否、閉じていない文字列、制御文字で見積もりを止めること
- `json_lone_surrogate`: `keep` の解析と出力を Node の `JSON.stringify(JSON.parse(x))` の結果と突き合わせる 11 件 (単独の高位・低位、大文字の 16 進、低位の後ろの高位、対、U+10FFFF、オブジェクトのキー)、WTF-8 の持ち方、既定の `replace`、解析を経ない文字列の対と単独、サロゲートでない並びの素通し、解析し直しの往復、予算
- `json_number_parse`: 範囲外の ±Infinity と ±0 (巨大な指数を含む)、最大値と非正規化数、`-0`、指数の大文字、小数点が `,` のロケールでの往復 (ロケールが無い環境では確かめない)
- `json_object_index`: 2000 個のキーと重複 (最初の位置・最後の値)、前置きが同じキーと空のキーの区別

既存のテストの期待値を変えたもの: `cpp/tests/core_test.cpp` の `json_roundtrip` で `Json(1e20).dump()` を `1e+20` から `100000000000000000000` に (D-2)。`cpp/tests/log_test.cpp` に `log_format_delete` を足した。`core_test.cpp` の対にならないサロゲートの期待値 (U+FFFD) は既定の `replace` のままなので変えていない。

キーの衝突で 2 乗時間になる入力は標準ライブラリのハッシュの実装に依るので、時間を測るテストは置かない (索引が木であることで保証する)。

テストはビルドまで確認した。実行 (`ctest`・サニタイザ) は人間の許可を得てから行う。
