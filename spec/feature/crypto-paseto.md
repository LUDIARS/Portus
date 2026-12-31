# 暗号・PASETO・JS 互換の文字列 (C++)

Aedilis の C++ 移行の段階 0 にあたる P1 (Aedilis `spec/feature/cpp-migration/stage0-portus.md`、不足 G4・G5・G6・G15 と auth / meetings の文字列要件)。Node から C++ へ移すサービスが、Cernere の PASETO v4.public トークンの検証と公開鍵の定期取得、ゲートウェイの Ed25519 署名の検証、定数時間比較、Node と同じ値になる文字列処理 (`Date.parse`・`Number()`・`toISOString`・UTF-8 decode・UTF-16 長・`trim`) を Portus の共通部品で行えるようにする。

- 暗号のプリミティブは自作しない。Ed25519・PEM の読み取り・定数時間比較は `src/core/crypto.cpp` から OpenSSL を呼ぶ (DESIGN.md §1.2)。自作するのは PASETO の組み立て (PAE と claim の検査) と文字列の規則だけ
- 公開ヘッダ (`portus/crypto.hpp`・`portus/paseto.hpp`・`portus/paseto_refresh.hpp`・`portus/text.hpp`・`portus/util.hpp`) は C++17 で読める。C++23 は `.cpp` の中だけ
- 公開鍵の集合は取得関数と周期を引数にする (stage0 の P1 の行)。Portus は取得の繰り返し (起動時に 1 回 + 周期ごと、重ねない、失敗時は鍵を残す、結果の報告) を持つ。Cernere の経路名 `/.well-known/cernere-public-key`、6 時間という周期の値、ログの文言は呼び出し側 (Aedilis の `cpp/`) が渡す (stage0「Aedilis 側に置くもの」)

## 呼び出し元

| 部品 | 呼び出し元 (Aedilis の段階) | 用途 |
|---|---|---|
| `ed25519_verify`・`ed25519_public_from_pem` | 段階 5 チェックイン | attestation・位置の宣言の署名検証 (`crypto.verify(null, …)`)、登録時の鍵検査 (`isValidPublicKeyPem`) |
| `constant_time_equal` | 段階 3 予約アクセス文脈の HMAC、段階 5 ゲートウェイトークン、段階 6 会議の端末 digest、段階 7 OAuth state | Node の `timingSafeEqual` |
| `base64url_decode_strict` | 段階 3 PASETO・GLab 所属宣言、段階 5 attestation | D-5 (正規形だけを受ける) |
| `base64_decode_lenient` | 段階 3 鍵配布 JSON の `public_key` (`parse_paseto_key_set` の中) | Node の `Buffer.from(s, 'base64')` |
| `hex_decode` | 段階 5 `tokenHashesMatch`、段階 6 端末 digest | 保存した 16 進の復号 |
| `paseto_v4_public_verify`・`PasetoKeyRing`・`parse_paseto_key_set` | 段階 3 認証 (`verifyToken`) | `kind`・`sub`・管理者の判定は Aedilis 側 |
| `PasetoKeyRefresher` | 段階 3 認証 (`startAuth` / `refreshPublicKeys`) | 経路名・6 時間・ログの文言は Aedilis 側 |
| `parse_iso8601_ms(text)` (厳密版) | 段階 3 (PASETO の `iat`・`nbf`・`exp`、Composite の `expiresAt`)、段階 6 (grant の期限・会議の `range()`)、段階 7 (Google の `expiresAt`) | `Date.parse` (D-5)。送り手は `toISOString` かオフセット付きだけを出す |
| `parse_iso8601_ms(text, local_to_utc)` | 段階 4 予約の `parseMinute` (reservation.md §7 P1)、段階 5 `positionAt` の日時の形 (checkin.md 7.6) | オフセットの無い日時をプロセスの地方時で読む Node の動作。変換関数は Aedilis が拠点の時刻帯から作る |
| `js_number` | 段階 5 `lat`・`lon`・`accuracyM`・`positionAt` (checkin.md 7.6)、`from` などの数値クエリ (`numQuery`)、`CHECKIN_PASSKEY_STREAK_WARN`、Vantan の `grade` | JS の `Number(string)` |
| `iso_time` (`toISOString` 互換に修正) | 段階 4・5 の UTC 日付の集計 (`toISOString().slice(0, 10)`)、段階 6 会議の `range()` の戻り値と `slots_json`、段階 7 Google の `expiresAt` | `Date.prototype.toISOString` (meetings-core.md §10.3 の 9) |
| `utf8_decode_lossy` | 段階 3 `bookingPrincipal` の本文 (`bodyHash`)、各段階の JSON 本文 | Hono の `c.req.text()` / `json()` |
| `utf16_length` | 段階 3 所属宣言 (32768・200・300 符号単位)、段階 6 (`displayName` 80、`code` 2048) | JS の `String#length` |
| `ecma_trim` | 段階 3 `extractToken`、段階 5 `field()`、段階 6 `displayName` | JS の `String#trim` |

Actio も同じ PASETO 検証と公開鍵の定期取得を使う予定 (Aedilis `lib-portus.md` §13 G5、`lib-actio-cpp.md` §7)。

## API

```cpp
// portus/crypto.hpp (追加分)
bool ed25519_verify(std::string_view public_key, std::string_view message, std::string_view signature);
constexpr std::size_t kPemMaxBytes = 64 * 1024;
std::optional<std::string> ed25519_public_from_pem(std::string_view pem);
struct Ed25519PemPair { std::string private_key; std::string public_key; };
Ed25519PemPair ed25519_generate_pem();
bool constant_time_equal(std::string_view a, std::string_view b);
std::string base64_decode_lenient(std::string_view text);
bool base64url_decode_strict(std::string_view text, std::string& out);
bool hex_decode(std::string_view text, std::string& out);

// portus/paseto.hpp
std::optional<PasetoOpened> paseto_v4_public_open(token, public_key, implicit_assertion = {}, max_token_bytes = kPasetoMaxTokenBytes);
struct PasetoClaimOptions { std::optional<std::int64_t> now_ms; std::optional<std::string> audience; };
PasetoClaimStatus validate_paseto_claims(const Json& payload, const PasetoClaimOptions& options);
struct PasetoVerifyOptions { std::optional<std::int64_t> now_ms; std::optional<std::string> audience; std::string implicit_assertion; std::size_t max_token_bytes; std::size_t max_json_depth; };
std::optional<PasetoVerified> paseto_v4_public_verify(token, public_key, const PasetoVerifyOptions& options);
struct PasetoSkippedKey { std::string kid; std::size_t decoded_length; };
PasetoKeySet parse_paseto_key_set(const Json& body, std::size_t max_entries = kPasetoMaxKeySetEntries);
class PasetoKeyRing { merge(keys) -> PasetoMergeResult; verify_any(token, options) -> optional<PasetoVerified>; size(); };

// portus/paseto_refresh.hpp
struct PasetoRefreshReport { bool ok; std::string error; std::vector<PasetoSkippedKey> skipped; PasetoMergeResult merged; std::size_t total; };
class PasetoKeyRefresher {
	using Fetch = std::function<Json()>;
	using Report = std::function<void(const PasetoRefreshReport&)>;
	PasetoKeyRefresher(EventLoop& loop, ThreadPool& pool, PasetoKeyRing& ring, Fetch fetch, std::chrono::milliseconds period, Report report = {});
	void start();
	void stop();	// 破棄でも呼ぶ
};

// portus/text.hpp
std::optional<std::int64_t> parse_iso8601_ms(std::string_view text);
using LocalTimeToUtc = std::function<std::optional<std::int64_t>(std::int64_t wall_ms)>;
std::optional<std::int64_t> parse_iso8601_ms(std::string_view text, const LocalTimeToUtc& local_to_utc);
std::optional<double> js_number(std::string_view text);
std::string utf8_decode_lossy(std::string_view bytes, bool strip_bom = true);
std::size_t utf16_length(std::string_view utf8);
bool is_ecma_whitespace(char32_t code_point);
std::string_view ecma_trim(std::string_view utf8);

// portus/util.hpp (既存の関数の修正)
std::string iso_time(std::int64_t epoch_ms);	// toISOString と同じ形
```

Aedilis の段階 3 での組み立て例 (経路名・周期・ログの文言は Aedilis が決める。`log_*` はサービスのログ関数を表す):

```cpp
portus::PasetoKeyRing ring;   // サーバの寿命と同じだけ生かす
const std::string url = base + "/.well-known/cernere-public-key";
portus::PasetoKeyRefresher refresher(loop, background_pool, ring,
	[url] {   // ワーカーで呼ばれる。値で掴む (stop の後も走り終えるまで生きる)
		portus::FetchRequest request;
		request.timeout_ms = 10000;
		request.max_response_bytes = 64 * 1024;
		const portus::FetchResponse response = portus::fetch(url, request);
		if (!response.ok()) throw std::runtime_error("fetch failed: " + std::to_string(response.status));
		return portus::Json::parse(response.body, 8);
	},
	std::chrono::hours(6),
	[](const portus::PasetoRefreshReport& r) {
		for (const auto& s : r.skipped) log_warn("[auth] skipped kid=" + s.kid + " (length=" + std::to_string(s.decoded_length) + ")");
		if (r.ok) log_info("[auth] public keys refreshed: +" + std::to_string(r.merged.added + r.merged.replaced) + " total=" + std::to_string(r.total));
		else log_warn("[auth] refresh failed: " + r.error + " (cache=" + std::to_string(r.total) + ")");   // 鍵は残る
	});
refresher.start();   // すぐに 1 回、以後 6 時間ごと

// 要求ごと (どのワーカーからでもよい)
portus::PasetoVerifyOptions options;   // now_ms を省けば検査の時点の時計
options.audience = public_url;          // 空文字は設定不備として不成立
const auto verified = ring.verify_any(token, options);   // nullopt は 401 invalid_token
```

Node の `+${added}` は 32 バイトの鍵を `keyCache.set` するたびに数える (置き換えも含む) ので、`merged.added + merged.replaced` が同じ数になる。

## 振る舞い

### Ed25519 と PEM

- `ed25519_verify` は RFC 8032 の pure Ed25519。OpenSSL の `EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519)` と `EVP_DigestVerify` を呼ぶ。公開鍵 32 バイト・署名 64 バイト以外は検証せず false
- `ed25519_public_from_pem` は Node の `createPublicKey({ key, format: 'pem' })` と同じ順で OpenSSL を呼び、最初に見つかった形で決める (後ろの形は試さない)
  1. `PUBLIC KEY` (SPKI) を `PEM_bytes_read_bio` で探し、`d2i_PUBKEY`
  2. `RSA PUBLIC KEY` (PKCS#1) があればそこで決まる。RSA なので常に nullopt
  3. `CERTIFICATE` (X.509) を `d2i_X509` し、`X509_get_pubkey`
  4. どれも無ければ `PEM_read_bio_PrivateKey` (`PRIVATE KEY` など) で秘密鍵を読み、公開鍵を取り出す
- 鍵が Ed25519 (`EVP_PKEY_is_a(key, "ED25519")`) なら生の 32 バイトを返す。他の鍵種・読めない PEM・暗号化された秘密鍵は nullopt。Node の `isValidPublicKeyPem` は `ed25519_public_from_pem(pem).has_value()` に当たり、Ed25519 の証明書・PKCS#8 秘密鍵の PEM も受ける (既存の登録行を読めるようにするため)
- `ed25519_generate_pem` は新しい鍵を OpenSSL の `EVP_PKEY_Q_keygen` で作り、PKCS#8 と SPKI の PEM で返す。使うのは [サービスの鍵を作る道具](service-key.md)
- PEM のブロックの前後にある説明文は読み飛ばす (OpenSSL の PEM 読み取りと同じ)
- `PEM_bytes_read_bio` が確保した DER は、写しの確保が例外で抜けても解放する (RAII で持つ)

### 定数時間比較と復号

- `constant_time_equal` は長さが違えば false (長さは隠さない)。同じ長さなら `CRYPTO_memcmp`
- `base64url_decode_strict` は `[A-Za-z0-9_-]` だけを受け、`=`・長さ 4n+1・端数の文字の余りビットが 0 でない形を拒否する。空文字列は空のバイト列。失敗時は false で `out` は空
- `base64_decode_lenient` は Node の `Buffer.from(s, 'base64')` と同じ (Aedilis checkin.md 7.1 に固定した規則)。先頭から読み、`A-Z a-z 0-9 + / - _` を 6 ビット値として採り、それ以外の文字 (空白・改行・記号・非 ASCII のバイト) は読み飛ばし、`=` に出会ったら打ち切る。有効文字 4 個ごとに 3 バイト、端数が 2 個なら 1 バイト、3 個なら 2 バイト、1 個なら捨てる。余りビットは見ない。失敗しない
- `hex_decode` は偶数長の `[0-9a-fA-F]` だけを受ける。失敗時は false で `out` は空

### PASETO v4.public

署名層 (`paseto_v4_public_open`):

1. トークンが `max_token_bytes` を超えれば不成立 (Lorica の `byte_view::make` で範囲を決める)
2. 先頭が `v4.public.` (大小区別) でなければ不成立
3. 残りを `.` で分ける。区切りが 2 つ以上なら不成立。`v4.public.<本体>.` のように空のフッタは長さ 0 のフッタとして扱う (Node の `paseto` と同じ)
4. 本体とフッタを `base64url_decode_strict` で復号する。本体が 64 バイト未満なら不成立。末尾 64 バイトが署名、残りが `m`
5. `PAE("v4.public.", m, f, i)` に Ed25519 検証を掛ける。PAE は `LE64(要素数) ‖ 各要素の (LE64(長さ) ‖ 要素)`、LE64 は最上位ビットを 0 にした 64 ビット小端。全体の長さは `lorica::checked_add` で求めてから確保する

`paseto_v4_public_verify` は署名層の後、`m` を `utf8_decode_lossy(m, false)` (BOM は残し、不正な列は U+FFFD) してから `Json::parse(…, max_json_depth)` で読み、JSON オブジェクトでなければ不成立。続けて claim 層を通す。

claim 層 (`validate_paseto_claims`、npm `paseto` 3.x の `V4.verify(token, key, { audience })` と同じ条件。違いは `iat` と `nbf` に許す時計のずれだけ):

| 条件 | 結果 |
|---|---|
| `now_ms` を指定して 0 以下、または `audience` に空文字を指定 (設定の漏れ) | `invalid_options` (どのトークンも通さない) |
| payload が JSON オブジェクトでない | `not_object` |
| `iss`・`sub`・`aud` が在って文字列でない | `malformed_claim` |
| `audience` を指定したのに `aud` が無い・完全一致しない (末尾の `/` も区別) | `audience_mismatch` |
| `iat`・`nbf`・`exp` が在って、`parse_iso8601_ms` (厳密版) で読めない・0 ちょうど (JS の `!date.getTime()`) | `malformed_claim` |
| `iat > now + 10 秒` / `nbf > now + 10 秒` / `exp <= now` | `issued_in_future` / `not_yet_active` / `expired` |

`now` は `now_ms` を指定すればその値、省けば検査の時点の時計 (`portus::now_ms()`)。`audience` を省けば `aud` の値は照合しない (型は見る)。どちらも「指定しない」を既定にしたのは、設定を書き忘れても検査が緩まない (時刻 0 で期限が切れない・空の audience で照合が抜ける) ようにするため。

`iat` と `nbf` は、検査の時刻より 10 秒先 (`kPasetoMaxFutureSkewMs`、ちょうどまで) を許す。発行した側 (Cernere) の時計が検証する側より少し進んでいるだけで、ログイン直後の要求が 401 になるのを防ぐ。

- 幅は [FAPI 2.0 Security Profile](https://openid.net/specs/fapi-security-profile-2_0-final.html) 5.3.2.1 に合わせた。`iat` と `nbf` が 0〜10 秒先の JWT は受理を求め、60 秒より先は拒否を求めている。10 秒は、安全に響かずに相互運用が大きく良くなる値として選ばれている
- 60 秒まで広げない。発行と検証はどちらも LUDIARS の PC とサーバで、10 秒を超えるずれは時計の故障として見えたほうがよい
- `exp` には使わない。トークンの使える期限は 1 ミリ秒も延びない。署名と `aud` の検査も変わらない
- 幅は定数だけで、呼び出し側から変える口は持たない。設定で検査を緩められないようにするため

`jti`・`kid`・`kind`・`compositeGrant` などは見ない。`kind === "user_for_project"`、`sub` が空でない文字列、`role`・`displayName`・`projectKey` の取り出し、管理者の判定は呼び出し側の規則 (Aedilis `auth.md` §5.1 の 8)。フッタは署名対象に入るだけで解析しない。

鍵配布 JSON (`parse_paseto_key_set`):

- `{"keys":[{"kid":"...","public_key":"<標準 base64>"}]}` を読む。`keys` が配列でなければ空 (Node と同じ)
- `kid` と `public_key` がどちらも空でない文字列でない要素は黙って飛ばす
- `public_key` を `base64_decode_lenient` で復号し、32 バイトでない要素は復号後の長さを付けて `skipped` に入れる。呼び出し側が Node と同じ `[auth] skipped kid=<kid> (length=<n>)` を出す。公開鍵は秘密ではなく、符号化を厳しくしても守れるものが無いので、Node と同じ寛容さにして符号化の揺れで全ての鍵を落とさない
- `keys` の要素数が `max_entries` (既定 64) を超えれば `std::length_error`。一部だけを採らないので、取得の失敗として既存の鍵を使い続ける

鍵集合 (`PasetoKeyRing`):

- `merge` は kid ごとに鍵を入れる。既にある kid は鍵を置き換え、並びの位置は最初のまま (JS の `Map#set` と同じ)。配布元から消えた kid も消さない (Node 版 Aedilis と同じ。消す方針への変更は段階 3 で判断する)
- 鍵が 32 バイトでない・kid が空か `kPasetoMaxKidBytes` (256) を超える・kid の数が `max_keys` (既定 256) に達した後の新しい kid は入れず、`rejected` に返す
- `verify_any` は kid を選ばず、入れた順に全ての鍵で試す。トークンの分解は 1 回だけ行い、署名が通った鍵で payload と claim を検査する。claim が通らなければ次の鍵へ進む (Node と同じ)。`v4.public.` で始まらないトークン・鍵が 1 つも無いときは鍵を試さない
- どのスレッドから呼んでもよい。`merge` は写しを作って差し替える (copy-on-write)。`verify_any` はロックの中で現在の版を取り出すだけで、検証はロックの外で行う

### 公開鍵の定期取得 (`PasetoKeyRefresher`)

Node 版 Aedilis の `startAuth` / `refreshPublicKeys` (auth.md §4.2) の繰り返しの部分を持つ。

- `start` ですぐに 1 回取得し、以後 `period` ごとに取得する。タイマー (`EventLoop::set_timer(…, repeat)`) はループスレッドで張り、取得はワーカー (`ThreadPool::submit`) で行う。`start` はどのスレッドから呼んでもよく (ループが回っていなければその場で、回っていればループへ渡す)、2 回目以降と `stop` の後は何もしない
- 1 回の取得: `fetch()` → `parse_paseto_key_set` → `ring.merge` → `report`。`fetch` の例外・鍵配布の要素数超過・`merge` の確保失敗は `ok = false` と理由 (`what()`) を報告し、鍵集合は変えない。型の分からない例外も同じ (`unknown error`)
- 前の取得 (`fetch` から `report` まで) が終わっていなければ、その周期の取得は飛ばす (同時に 2 本走らせない)。飛ばした周期は報告しない
- ワーカーの待ち行列が満杯で渡せなかったときは取得せず、ループスレッドから `ok = false` (`worker queue full`) を報告する
- `report` は 1 回の取得ごとに 1 回呼び、同時には呼ばない。`total` は報告の時点の鍵の数 (Node のログの `total=` と `cache=`)。`report` が投げた例外は捨てる (ワーカー・ループを `std::terminate` で止めない)
- `stop` はタイマーを止め、以後 `ring` と `report` に触れない。取得中なら結果を捨てる。`fetch` 自体は取り消せないので走り終えるのを待たない。`report` の途中ならその `report` が戻るまで待つ。`report` の中から呼んでもよい。2 回目以降は何もしない。破棄でも呼ぶ
- 寿命: `loop`・`pool`・`ring` は refresher より長く生かす。ワーカーに渡した仕事は内部の状態を共有で持つので、refresher を壊した後に戻った取得も内部の状態だけを触って終わる。`fetch` は `stop` の後も走り終えるまで生きるので、掴む物は値で持つ
- `report` をループの上の `stop` が待つことがあるので、`report` の中で `dispatch_sync` しない (`post` を使う)

### JS 互換の文字列

`parse_iso8601_ms(text)` (厳密版) は ECMAScript の Date Time String Format (Date.parse が ISO 文字列として読む形) だけを受ける (D-5)。

- 形: `YYYY`・`YYYY-MM`・`YYYY-MM-DD` (UTC)、またはそれに `THH:mm`・`THH:mm:ss`・`THH:mm:ss.小数` と `Z` か `±HH:mm` を続けたもの。年は 4 桁か符号付き 6 桁 (`-000000` は不可)
- V8 と同じ扱い: 小数秒は 1 桁以上を読み、ミリ秒未満を切り捨てる。日は 1〜31 を受け、月の長さを超えた分は翌月へ繰り越す (`2026-02-30` は 3 月 2 日)。`24:00` は分・秒・ミリ秒が 0 のときだけ受けて翌日 0 時。オフセットの時は 0〜23、分は 0〜59。結果が ±8.64e15 ms を超えれば不成立
- 受けない形: オフセットの無い日時 (JS は実行環境の地方時として読むので、拠点の TZ で値が変わる)、小文字の `t`・`z`、空白区切り、前後の空白、V8 独自の書式 (`Wed, 01 Jan 2020 ...`・`2028/01/01` など)

`parse_iso8601_ms(text, local_to_utc)` は同じ形を受け、オフセットの無い日時 (時刻はあるが `Z` も `±HH:mm` も無いもの) だけを地方時として読む (ECMAScript と同じ)。

- `local_to_utc(wall_ms)` には、書かれた日付と時刻を UTC とみなしたミリ秒を渡す。戻り値は UTC のミリ秒で、その地方時が表せないなら nullopt (全体も nullopt)
- 日付だけの形 (UTC) とオフセット付きの形には `local_to_utc` を呼ばない。形の崩れた文字列・V8 独自の書式も呼ばずに nullopt
- `wall_ms` が ±(8.64e15 + 10 日) を超えれば呼ばずに nullopt (変換関数へ桁のあふれうる値を渡さない)。変換後の値も ±8.64e15 ms を超えれば nullopt
- `local_to_utc` が空なら厳密版と同じ
- 変換関数は呼び出し側が作る。Portus はプロセスの時刻帯を読まない (拠点の TZ を確かめてから決めるため。reservation.md §10.5 R1)。たとえば拠点が Asia/Tokyo (夏時間なし) なら `wall_ms - 9 * 3600000`

`js_number` は JS の `Number(string)` (Aedilis checkin.md 7.6 に固定した規則):

1. 前後の ECMAScript の空白 (`ecma_trim` と同じ集合) を除く。空なら `0`
2. `0x`/`0X` + 16 進数字 1 個以上、`0o`/`0O` + 8 進、`0b`/`0B` + 2 進 (符号不可、小数不可)。値は最近接偶数で double に丸め、2^1024 以上は `Infinity`
3. それ以外は `[+-]?` に続けて `Infinity`、または `数字+ ('.' 数字*)? 指数?`、または `'.' 数字+ 指数?` (指数 = `[eE][+-]?数字+`)。先頭の 0 は許す (`007` = 7)。`_` 区切り・`inf`・`NaN`・全角数字は不可
4. どれにも合わなければ NaN (nullopt)。値は最近接偶数丸めで double にする (`src/core/read_float.cpp`)。上にあふれれば ±`Infinity`、下にあふれれば符号付きの 0。`Infinity` も値として返すので、有限かどうかは呼び出し側で見る

`iso_time` は `Date.prototype.toISOString` と同じ形にした。年 0〜9999 は `YYYY-MM-DDTHH:mm:ss.sssZ`、それ以外は符号付き 6 桁 (`-000001-…`・`+010000-…`)。負のエポックは -∞ 方向へ切り捨てて数える (`-1` は `1969-12-31T23:59:59.999Z`)。`|epoch_ms| > 8.64e15` は `std::out_of_range` (JS の `RangeError`)。暦は `gmtime` を使わずに数える (Windows の `gmtime_s` は負の `time_t` で失敗し、結果が未初期化のまま使われていた)。

`utf8_decode_lossy` は WHATWG Encoding の UTF-8 decode。不正な列を最大部分列ごとに U+FFFD にする (TextDecoder・`Buffer#toString` と同じ)。`strip_bom` が真なら先頭の BOM を 1 つだけ除く (TextDecoder・`Request#text`)。

`utf16_length` は JS の文字列の `length`。不正な列は `utf8_decode_lossy` と同じく U+FFFD (1 単位)、U+10000 以上は 2 単位として数える。BOM は除かない。

`ecma_trim` は `String.prototype.trim`。両端から WhiteSpace と LineTerminator (U+0009〜U+000D、U+0020、U+00A0、U+1680、U+2000〜U+200A、U+2028、U+2029、U+202F、U+205F、U+3000、U+FEFF) を除いた範囲を返す。U+0085・U+180E・U+200B は除かない。不正なバイトは空白とみなさない (復号してから trim した結果と同じ範囲になる)。

## 上限

| 対象 | 上限 | 超えたとき |
|---|---|---|
| PASETO トークン | 16KiB (`kPasetoMaxTokenBytes`、`PasetoVerifyOptions::max_token_bytes` で変更可) | 不成立 |
| PASETO payload の JSON の入れ子 | 16 (`kPasetoMaxJsonDepth`) | 不成立 |
| 鍵配布 JSON の `keys` の要素数 | 64 (`kPasetoMaxKeySetEntries`) | `std::length_error` (定期取得では取得の失敗として報告) |
| 鍵集合の kid の数 / kid の長さ | 256 / 256 バイト | 入れずに `rejected` |
| 定期取得の同時実行 | 1 本 (取得中の周期は飛ばす) | 飛ばす |
| PEM | 64KiB (`kPemMaxBytes`) | nullopt |
| `utf8_decode_lossy` の出力 | 入力の 3 倍が `size_t` に収まること (`lorica::checked_multiply`) | `std::length_error` |
| `js_number` の 0x / 0o / 0b の有効ビット | 1024 (それ以上は桁を変換せず `Infinity`) | `Infinity` |
| PAE の長さ | `lorica::checked_add` で桁あふれを検査 | 不成立 |
| `local_to_utc` に渡す値 | ±(8.64e15 + 10 日) | nullopt |

鍵配布の応答の大きさ (`fetch` の `max_response_bytes`、推奨 64KiB) と取得の期限は、取得関数の中で呼び出し側が決める。

## エラー時の動作

- 検証の関数は bool・nullopt・`PasetoClaimStatus` で結果を返し、入力が不正でも例外を出さない
- 例外は次だけ: OpenSSL の確保失敗 (`std::runtime_error`、`crypto: alloc failed`)、`parse_paseto_key_set` の要素数超過と `utf8_decode_lossy` の長さ計算のあふれ (`std::length_error`)、`iso_time` の範囲外 (`std::out_of_range`)、`PasetoKeyRefresher` の構築時の引数 (`fetch` が空、`period` が 1ms 未満か `int` に収まらない: `std::invalid_argument`)
- `PasetoKeyRefresher` は取得・解析・追加の例外を外へ出さず、`PasetoRefreshReport` で報告する
- claim 層の設定の漏れ (`now_ms` が 0 以下、空の `audience`) は例外にせず `invalid_options` で不成立にする。要求ごとに 401 になり、どのトークンも通らない
- 検証に失敗した PEM・署名の解析で OpenSSL のエラーキューに積まれたものは、関数を出る前に戻す (`ERR_set_mark` / `ERR_pop_to_mark`)。後で TLS などが読むエラーに紛れさせない
- 暗号化された PEM でもパスフレーズを求めない。OpenSSL の既定のコールバックは端末から読もうとしてサーバを止めうるので、常に断るコールバックを渡す
- 秘密値・トークン本体をログや例外の文言に入れない

## Node との差 (意図したもの)

| 項目 | Node | Portus | 理由 |
|---|---|---|---|
| base64url の復号 | `Buffer.from(s, 'base64url')` は不正文字を読み飛ばし、パディングと余りビットを許す | 正規形だけ | D-5。Node・Cernere が作るトークンは正規形 |
| 鍵配布の `public_key` | `Buffer.from(s, 'base64')` (寛容) | 同じ規則 (`base64_decode_lenient`)。非 ASCII の文字は読み飛ばす | V8 の 2 バイト文字列は下位バイトで読まれうる (checkin.md §10.6 の 1)。Cernere は ASCII だけを出す |
| 日時の解析 (厳密版) | `new Date(s)` は地方時・独自書式も受ける | ISO 8601 / RFC 3339 の形だけ。オフセットの無い日時も受けない | D-5。PASETO・期限の値は Cernere・Google が `toISOString` 形式で出す (auth.md §10.4 の 4) |
| 日時の解析 (地方時つき) | オフセットの無い日時はプロセスの地方時 | 呼び出し側の変換関数で地方時として読む。独自書式は受けない | 形の差は D-5 (reservation.md §10.5 R1、checkin.md §10.5)。地方時の値は変換関数次第 |
| claim の型 | npm `paseto` の判定に従う | 在れば (値が `null` でも) 型を検査し、`aud` の型は `audience` 未指定でも見る | 拒否側に倒す。Cernere は全て文字列で出す |
| `iat`・`nbf` の時計のずれ | npm `paseto` の `clockTolerance` は既定 0。指定すると `exp` にも効く | 10 秒。`exp` には効かない | 発行直後のトークンを断らない (上の「PASETO v4.public」) |
| claim の設定 | `now` が 0 の Date・不正な `audience` は TypeError | `invalid_options` で不成立。`now_ms` を省けば今の時計 | 同じく拒否側 (例外ではなく不成立) |
| 公開鍵の定期取得の重なり | `setInterval` は前の取得を待たない | 取得中の周期は飛ばす | 同じ鍵を 2 本で取りに行かない。結果 (鍵集合) は同じ |
| 定期取得の失敗 | 途中まで足した鍵は残る | 一部だけを足すことは無い (読み切ってから足す) | 鍵配布の読み取りは追加の前に終わる |
| kid・鍵配布の要素 | 数は無制限。文字列でない `kid` も受け、文字列でない `public_key` は例外で取得失敗 | 256 kid・64 要素まで。文字列でない要素は飛ばす | DESIGN.md §4.4 (外から来る入力で伸びるものに上限) |
| payload の JSON | 入れ子は実質無制限 | 16 まで | 同上。Cernere の payload は 2 段程度 |
| PEM | 大きさ無制限。暗号化 PEM はパスフレーズを要求して失敗 | 64KiB まで。パスフレーズを求めず失敗 | 同上。結果 (失敗) は同じ |

## テスト

`cpp/tests/` に足し、`portus_tests` に登録した。

- `crypto_test.cpp`: RFC 8032 §7.1 の TEST 1〜3 (Ed25519) を検証し、署名・メッセージ・鍵の 1 ビットの改ざんと長さ違いを拒否する。テストの中で OpenSSL が作った Ed25519 鍵から SPKI・X.509 証明書・PKCS#8 の PEM を作り、同じ公開鍵が取れること、Node と同じ順で最初の形に決まること (証明書より SPKI、秘密鍵より証明書、PKCS#1 の RSA と壊れた SPKI でそこで決まること)、RSA・P-256・暗号化 PKCS#8・壊れた PEM・上限超過を拒否することを確かめる。定数時間比較、厳密な base64url と 16 進の復号の受理と拒否、寛容な base64 の復号 (パディングの過不足・両方のアルファベット・余りビット・空白と改行と非 ASCII の読み飛ばし・`=` での打ち切り・端数 1 文字の破棄)
- `paseto_test.cpp`: PASETO 公式テストベクタ v4 (`paseto-standard/test-vectors` の `v4.json`) の 4-S-1・4-S-2・4-S-3 を署名層で開き、payload とフッタが一致すること、暗黙のアサーションが署名対象に入ること。テスト側で OpenSSL と自前の PAE で署名し直すと公式ベクタと同じトークンになること。別の鍵・改ざん・前置き違い・区切りの過多・パディングや余りビットのある base64url・64 バイト未満・上限超過の拒否。claim 層の境界 (`iat`・`nbf` は 10 秒先ちょうどまで可で、1 ミリ秒超えると不可、`exp == now` 期限切れ、エポック 0 と地方時の拒否、`aud` の完全一致と欠落)、設定の漏れ (`now_ms` が 0・負、空の `audience`) の `invalid_options` と verify・`verify_any` での不成立、`now_ms` を省いたときの時計での検査。公式ベクタの `exp` の直前と当時刻。Cernere と同じ形の claim を署名した検証、JSON でない payload・BOM・不正な UTF-8 (U+FFFD で読む)・入れ子の上限。鍵配布 JSON の読み取り (パディング無し・改行入り・URL 安全の鍵を採ること、長さ違いを長さ付きで返すこと) と上限、鍵集合の置き換え・消さないこと・上限・別スレッドからの同時の検証と追加
- `paseto_refresh_test.cpp`: 偽の取得関数 (ネットワークに繋がない) で、`start` での即時取得と報告の中身 (`added`・`skipped`・`total`)、2 回目の `start` が何もしないこと、取得関数の例外・要素数超過・型の分からない例外で鍵集合が変わらず理由を報告すること、周期ごとの取得と `stop` の後に鍵集合と報告が変わらないこと、取得中の周期を飛ばして同時に 1 本しか走らないこと、取得中の `stop` が待たずに戻りその結果を捨てること、`report` の中からの `stop`、ワーカーの待ち行列が満杯のときの失敗の報告、構築時の引数の検査
- `text_test.cpp`: ISO 8601 の受理値と拒否 (期待値は Node 24 の `Date.parse` で採った値)、地方時つきの解析 (変換関数に渡す値、日付だけ・オフセット付きで呼ばないこと、範囲の判定が変換の後であること、変換前の値の関門)、`Number()` (checkin.md 7.6 の例、10 進・指数・0x / 0o / 0b・最近接偶数・桁あふれ・空白・NaN になる形)、`iso_time` の `toISOString` 互換 (負のエポック、年 0 と -1、10000 年、±8.64e15、範囲外の例外、解析との往復)、WHATWG UTF-8 decode (TextDecoder の出力)、UTF-16 長 (`String#length`)、`trim` の空白集合

公式ベクタ (RFC 8032・PASETO v4) の値は、Node 24 の `crypto.verify` (OpenSSL) で署名が通ることを確かめてから固定した。地方時つきの解析・`Number()`・`toISOString` の期待値は ECMAScript の規則 (Aedilis の領域仕様に固定したもの) から求めた値で、Node での採取はしていない。テストの実行 (`ctest`、ASan + UBSan、TSan) は人間の許可を得てから行う。
