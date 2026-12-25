// Domain: foundation-runtime
#pragma once
//PASETO v4.public の検証 (署名層と claim 層) と、検証に使う公開鍵の集合
//  鍵配布 JSON の読み取りと鍵の保持はここ。定期取得 (取得関数と周期を受ける) は portus/paseto_refresh.hpp の PasetoKeyRefresher
//  仕様: https://github.com/paseto-standard/paseto-spec (Version 4 の public、PAE)
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "portus/json.hpp"

namespace portus {

constexpr std::size_t kPasetoMaxTokenBytes = 16 * 1024;	//トークン全体の上限 (ヘッダ 16KiB に収まる大きさ)
constexpr std::size_t kPasetoMaxJsonDepth = 16;			//payload の JSON の入れ子の上限
//iat と nbf が検査の時刻より先でも通す幅 (ちょうどまで通す)。発行した側の時計が進んでいるときに、出したばかりのトークンを断らないため
//  exp には使わない (期限は延びない)。値は FAPI 2.0 Security Profile 5.3.2.1 が受理を求める 10 秒
constexpr std::int64_t kPasetoMaxFutureSkewMs = 10 * 1000;

//署名層の結果。どちらも署名で守られた生のバイト列
struct PasetoOpened {
	std::string payload;	//m (未解析)
	std::string footer;		//f (未解析。無ければ空)
};

//署名層。"v4.public." + base64url(m || 署名 64 バイト) [+ "." + base64url(f)] を分け、PAE("v4.public.", m, f, i) に Ed25519 検証を掛ける
//  public_key は生の 32 バイト。base64url は正規形だけを受ける ('='・余りビット・別のアルファベットは不正)
//  前置きの違い・区切りの過多・m || 署名 が 64 バイト未満・max_token_bytes 超過・署名不一致は nullopt
std::optional<PasetoOpened> paseto_v4_public_open(std::string_view token, std::string_view public_key,
	std::string_view implicit_assertion = {}, std::size_t max_token_bytes = kPasetoMaxTokenBytes);

enum class PasetoClaimStatus {
	ok,
	invalid_options,	//now_ms が 0 以下、audience が空文字 (呼び出し側の設定不備。どのトークンも通さない)
	not_object,			//payload が JSON オブジェクトでない
	malformed_claim,	//iss・sub・aud が文字列でない。iat・nbf・exp が日時の文字列でない (エポック 0 ちょうども不正)
	audience_mismatch,	//audience を指定したのに aud が無い・一致しない
	issued_in_future,	//iat > now + kPasetoMaxFutureSkewMs
	not_yet_active,		//nbf > now + kPasetoMaxFutureSkewMs
	expired,			//exp <= now
};

//設定の漏れで検査が緩まないよう、どちらも「指定しない」を既定にして安全側へ倒す
//  now_ms: 指定しなければ検査の時点の時計 (portus::now_ms)。指定して 0 以下なら invalid_options (npm paseto も now が 0 の Date を拒否する)
//  audience: 指定しなければ aud の値を照合しない (型は見る)。指定したら完全一致。空文字の指定は設定の欠落とみなし invalid_options
struct PasetoClaimOptions {
	std::optional<std::int64_t> now_ms;		//検査に使う現在時刻 (UNIX エポックのミリ秒)
	std::optional<std::string> audience;
};

//claim 層。npm paseto 3.x の V4.verify と同じ条件で登録済み claim を検査する。違いは iat と nbf に許す時計のずれだけ (npm の既定は 0)
//  在れば検査する: iss・sub・aud は文字列。iat・nbf・exp は parse_iso8601_ms で読める文字列で、iat と nbf は now + kPasetoMaxFutureSkewMs 以下、exp > now
//  jti・kid など他の claim は見ない
PasetoClaimStatus validate_paseto_claims(const Json& payload, const PasetoClaimOptions& options);

struct PasetoVerifyOptions {
	std::optional<std::int64_t> now_ms;		//PasetoClaimOptions と同じ (指定しなければ検査の時点の時計)
	std::optional<std::string> audience;	//PasetoClaimOptions と同じ (指定しなければ照合しない。空文字は不成立)
	std::string implicit_assertion;			//暗黙のアサーション (Aedilis は空)
	std::size_t max_token_bytes = kPasetoMaxTokenBytes;
	std::size_t max_json_depth = kPasetoMaxJsonDepth;
};

struct PasetoVerified {
	Json payload;		//JSON オブジェクト
	std::string footer;	//生のバイト列 (解析しない)
};

//署名層 → payload の解析 → claim 層。どこかで不成立なら nullopt (鍵の確保の失敗だけ std::runtime_error)
//  payload は不正な UTF-8 を U+FFFD にしてから JSON として読む (Node の Buffer#toString と同じ。BOM は除かないので解析に失敗する)
std::optional<PasetoVerified> paseto_v4_public_verify(std::string_view token, std::string_view public_key, const PasetoVerifyOptions& options);

//公開鍵 1 つ。key は生の 32 バイト
struct PasetoPublicKey {
	std::string kid;
	std::string key;
};

//鍵配布の JSON から採らなかった要素 (呼び出し側がログに出す。Node は "[auth] skipped kid=<kid> (length=<n>)")
struct PasetoSkippedKey {
	std::string kid;
	std::size_t decoded_length = 0;	//復号後の長さ (32 でなかった)
};

struct PasetoKeySet {
	std::vector<PasetoPublicKey> keys;		//本文に現れた順
	std::vector<PasetoSkippedKey> skipped;
};

constexpr std::size_t kPasetoMaxKeySetEntries = 64;

//{"keys":[{"kid":"...","public_key":"<標準 base64>"}, ...]} を読む (取得は PasetoKeyRefresher か呼び出し側)
//  keys が配列でなければ空。kid と public_key が空でない文字列でない要素は黙って飛ばす
//  public_key は base64_decode_lenient (Node の Buffer.from(s, 'base64') と同じ) で復号し、32 バイトでない要素は skipped に入れる
//  keys の要素数が max_entries を超えれば std::length_error (一部だけを採ることはしない)
PasetoKeySet parse_paseto_key_set(const Json& body, std::size_t max_entries = kPasetoMaxKeySetEntries);

constexpr std::size_t kPasetoMaxRingKeys = 256;
constexpr std::size_t kPasetoMaxKidBytes = 256;

struct PasetoMergeResult {
	std::size_t added = 0;				//新しく入れた kid の数
	std::size_t replaced = 0;			//既にある kid の鍵を置き換えた数 (並びの位置は最初のまま)
	std::vector<std::string> rejected;	//入れなかった kid (鍵が 32 バイトでない・kid が空か長すぎる・集合が満杯)。kPasetoMaxKidBytes で切る
};

//検証に使う公開鍵の集合。どのスレッドから呼んでもよい (ワーカーが verify_any し、背景仕事が merge する)
//Thread-safety: thread-safe
//  鍵は消さない (配布元から消えた kid も残す。Node 版 Aedilis と同じ)。kid の数は max_keys まで
class PasetoKeyRing {
public:
	explicit PasetoKeyRing(std::size_t max_keys = kPasetoMaxRingKeys);

	PasetoMergeResult merge(const std::vector<PasetoPublicKey>& keys);

	//kid を選ばず、入れた順に全ての鍵で試す。署名と claim の両方が通った最初の鍵の結果を返す
	//  "v4.public." で始まらないトークン・鍵が 1 つも無いときは鍵を試さず nullopt
	std::optional<PasetoVerified> verify_any(std::string_view token, const PasetoVerifyOptions& options) const;

	std::size_t size() const;

private:
	using Keys = std::vector<PasetoPublicKey>;

	std::size_t max_keys_;
	mutable std::mutex mutex_;
	std::shared_ptr<const Keys> keys_;	//merge は新しい版に差し替えるだけで中身を変えない。読む側は取り出した版をロックの外で使う
};

}
