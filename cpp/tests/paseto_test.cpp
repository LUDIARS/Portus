// Domain: foundation-runtime
#include "portus/crypto.hpp"
#include "portus/json.hpp"
#include "portus/paseto.hpp"
#include "portus/util.hpp"
#include "test.hpp"

#include <openssl/evp.h>

#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace portus;

namespace {

//paseto-standard/test-vectors の v4.json。4-S-1〜4-S-3 は同じ鍵で、payload の exp は 2022-01-01T00:00:00+00:00
const char* const kVectorPublicKey = "1eb9dbbbbc047c03fd70604e0071f0987e16b28b757225c11f00415d0e20b1a2";
const char* const kVectorSeed = "b4cbfb43df4ce210727d953e4a713307fa19bb7d9f85041438d9e11b942a3774";
const char* const kVectorPayload = "{\"data\":\"this is a signed message\",\"exp\":\"2022-01-01T00:00:00+00:00\"}";
const char* const kVectorFooter = "{\"kid\":\"zVhMiPBP9fRf2snEcT7gFTioeA9COcNy9DfgL1W60haN\"}";
const char* const kVectorAssertion = "{\"test-vector\":\"4-S-3\"}";
const char* const k4S1 =
	"v4.public.eyJkYXRhIjoidGhpcyBpcyBhIHNpZ25lZCBtZXNzYWdlIiwiZXhwIjoiMjAyMi0wMS0wMVQwMDowMDowMCswMDowMCJ9"
	"bg_XBBzds8lTZShVlwwKSgeKpLT3yukTw6JUz3W4h_ExsQV-P0V54zemZDcAxFaSeef1QlXEFtkqxT1ciiQEDA";
const char* const k4S2 =
	"v4.public.eyJkYXRhIjoidGhpcyBpcyBhIHNpZ25lZCBtZXNzYWdlIiwiZXhwIjoiMjAyMi0wMS0wMVQwMDowMDowMCswMDowMCJ9"
	"v3Jt8mx_TdM2ceTGoqwrh4yDFn0XsHvvV_D0DtwQxVrJEBMl0F2caAdgnpKlt4p7xBnx1HcO-SPo8FPp214HDw"
	".eyJraWQiOiJ6VmhNaVBCUDlmUmYyc25FY1Q3Z0ZUaW9lQTlDT2NOeTlEZmdMMVc2MGhhTiJ9";
const char* const k4S3 =
	"v4.public.eyJkYXRhIjoidGhpcyBpcyBhIHNpZ25lZCBtZXNzYWdlIiwiZXhwIjoiMjAyMi0wMS0wMVQwMDowMDowMCswMDowMCJ9"
	"NPWciuD3d0o5eXJXG5pJy-DiVEoyPYWs1YSTwWHNJq6DZD3je5gf-0M4JR9ipdUSJbIovzmBECeaWmaqcaP0DQ"
	".eyJraWQiOiJ6VmhNaVBCUDlmUmYyc25FY1Q3Z0ZUaW9lQTlDT2NOeTlEZmdMMVc2MGhhTiJ9";
constexpr std::int64_t kVectorExpMs = 1640995200000;	//2022-01-01T00:00:00Z

//2 本目の鍵 (RFC 8032 §7.1 TEST 1 の公開鍵)
const char* const kOtherPublicKey = "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";

constexpr std::int64_t kNow = 1796906096789;	//2026-12-10T12:34:56.789Z
const char* const kAudience = "https://aedilis.example";

struct PkeyFree {
	void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
};
struct MdCtxFree {
	void operator()(EVP_MD_CTX* p) const { EVP_MD_CTX_free(p); }
};

std::string from_hex(const std::string& text) {
	std::string out;
	if (!hex_decode(text, out)) testing::report_failure(__FILE__, __LINE__, "bad hex in test vector: " + text);
	return out;
}

std::string vector_key() {
	return from_hex(kVectorPublicKey);
}

std::string other_key() {
	return from_hex(kOtherPublicKey);
}

//テスト側の署名は OpenSSL を直接呼び、PAE も自前で組む (ライブラリの実装と独立に作る)
std::string ed25519_sign(const std::string& seed, const std::string& message) {
	std::unique_ptr<EVP_PKEY, PkeyFree> key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
		reinterpret_cast<const unsigned char*>(seed.data()), seed.size()));
	std::unique_ptr<EVP_MD_CTX, MdCtxFree> ctx(EVP_MD_CTX_new());
	std::string signature(64, '\0');
	std::size_t len = signature.size();
	if (!key || !ctx || EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) != 1
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
		|| EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(&signature[0]), &len,
			// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
			reinterpret_cast<const unsigned char*>(message.data()), message.size()) != 1) {
		testing::report_failure(__FILE__, __LINE__, "Ed25519 signing failed");
	}
	return signature;
}

void append_le64(std::string& out, std::uint64_t n) {
	for (int i = 0; i < 8; ++i) {
		out.push_back(static_cast<char>(i == 7 ? (n & 0x7F) : (n & 0xFF)));
		n >>= 8;
	}
}

std::string pae(std::initializer_list<std::string> pieces) {
	std::string out;
	append_le64(out, pieces.size());
	for (const std::string& piece : pieces) {
		append_le64(out, piece.size());
		out += piece;
	}
	return out;
}

std::string sign_v4_public(const std::string& seed, const std::string& message, const std::string& footer = "",
	const std::string& implicit_assertion = "") {
	const std::string signature = ed25519_sign(seed, pae({ "v4.public.", message, footer, implicit_assertion }));
	std::string token = "v4.public." + base64url_encode(message + signature);
	if (!footer.empty()) token += "." + base64url_encode(footer);
	return token;
}

std::string sign_claims(const Json& claims) {
	return sign_v4_public(from_hex(kVectorSeed), claims.dump());
}

//Cernere が発行する user_for_project の claim と同じ形 (aud・iat・exp は ISO 8601)
Json cernere_claims(const std::string& aud, const std::string& iat, const std::string& exp) {
	return Json::object({
		{ "sub", "user-1" },
		{ "projectKey", "aedilis" },
		{ "role", "general" },
		{ "displayName", "山田" },
		{ "kind", "user_for_project" },
		{ "aud", aud },
		{ "iat", iat },
		{ "exp", exp },
		{ "jti", "jti-1" },
		{ "kid", "v1" },
	});
}

Json default_claims() {
	return cernere_claims(kAudience, iso_time(kNow - 1000), iso_time(kNow + 900000));
}

PasetoVerifyOptions cernere_options() {
	PasetoVerifyOptions options;
	options.now_ms = kNow;
	options.audience = kAudience;
	return options;
}

PasetoVerifyOptions vector_options() {
	PasetoVerifyOptions options;
	options.now_ms = kVectorExpMs - 1;
	return options;
}

}

TEST(paseto_official_vectors, "PASETO: 公式テストベクタ v4 の 4-S-1〜4-S-3 を署名層で開く") {
	const auto s1 = paseto_v4_public_open(k4S1, vector_key());
	CHECK(s1 && s1->payload == kVectorPayload && s1->footer.empty());
	const auto s2 = paseto_v4_public_open(k4S2, vector_key());
	CHECK(s2 && s2->payload == kVectorPayload && s2->footer == kVectorFooter);
	const auto s3 = paseto_v4_public_open(k4S3, vector_key(), kVectorAssertion);
	CHECK(s3 && s3->payload == kVectorPayload && s3->footer == kVectorFooter);

	//暗黙のアサーションは署名対象に入る
	CHECK(!paseto_v4_public_open(k4S3, vector_key()));
	CHECK(!paseto_v4_public_open(k4S3, vector_key(), "{\"test-vector\":\"4-S-2\"}"));
	CHECK(!paseto_v4_public_open(k4S1, vector_key(), kVectorAssertion));

	//テスト側の独立した署名が公式ベクタと同じトークンを作る (Ed25519 は決定的)
	CHECK_EQ(sign_v4_public(from_hex(kVectorSeed), kVectorPayload), std::string(k4S1));
	CHECK_EQ(sign_v4_public(from_hex(kVectorSeed), kVectorPayload, kVectorFooter), std::string(k4S2));
	CHECK_EQ(sign_v4_public(from_hex(kVectorSeed), kVectorPayload, kVectorFooter, kVectorAssertion), std::string(k4S3));
}

TEST(paseto_open_rejects, "PASETO: 別の鍵・改ざん・前置き違い・区切りの過多・正規形でない base64url・上限超過を拒否する") {
	const std::string t1 = k4S1;
	const std::string t2 = k4S2;
	const auto open_vector = [](const std::string& token) { return paseto_v4_public_open(token, vector_key()); };
	CHECK(open_vector(t1));

	CHECK(!paseto_v4_public_open(t1, other_key()));
	CHECK(!paseto_v4_public_open(t1, vector_key().substr(0, 31)));

	std::string tampered = t1;
	tampered[10] = 'f';	//payload の先頭バイトが変わる (base64url は正規形のまま)
	CHECK(!open_vector(tampered));
	CHECK(!open_vector(t2.substr(0, t2.rfind('.')) + ".e30"));	//フッタの付け替え

	CHECK(!open_vector("v4.local." + t1.substr(10)));
	CHECK(!open_vector("v3.public." + t1.substr(10)));
	CHECK(!open_vector("V4.public." + t1.substr(10)));
	CHECK(!open_vector(t1.substr(10)));
	CHECK(!open_vector(t2 + ".e30"));	//区切りが多い

	//末尾の '.' だけなら長さ 0 のフッタとして署名対象に入る (Node の paseto と同じ)
	const auto trailing = open_vector(t1 + ".");
	CHECK(trailing && trailing->footer.empty());

	//緩い復号なら同じバイト列になる形も、正規形でなければ拒否する
	CHECK(!open_vector(t1 + "=="));
	std::string extra_bits = t1;
	extra_bits.back() = 'B';
	CHECK(!open_vector(extra_bits));
	std::string standard_alphabet = t1;
	standard_alphabet[standard_alphabet.find('_')] = '/';
	CHECK(!open_vector(standard_alphabet));

	CHECK(!open_vector("v4.public." + base64url_encode(std::string(63, 'a'))));	//m || 署名 が 64 バイト未満
	CHECK(!open_vector("v4.public."));
	CHECK(!open_vector(""));

	CHECK(!paseto_v4_public_open(t1, vector_key(), {}, t1.size() - 1));
	CHECK(paseto_v4_public_open(t1, vector_key(), {}, t1.size()));
}

TEST(paseto_claim_rules, "PASETO claim: 型・aud・iat・nbf・exp を npm paseto と同じ境界で検査し、iat と nbf だけは時計のずれを許す") {
	using S = PasetoClaimStatus;
	PasetoClaimOptions options;
	options.now_ms = kNow;
	const auto check = [&](const Json& payload) { return validate_paseto_claims(payload, options); };

	CHECK(check(Json::object()) == S::ok);
	CHECK(check(Json::array()) == S::not_object);
	CHECK(check(Json("text")) == S::not_object);
	CHECK(check(Json::object({ { "iss", 1 } })) == S::malformed_claim);
	CHECK(check(Json::object({ { "sub", nullptr } })) == S::malformed_claim);
	CHECK(check(Json::object({ { "aud", Json::array({ "a" }) } })) == S::malformed_claim);
	CHECK(check(Json::object({ { "jti", 1 }, { "kid", nullptr }, { "kind", false } })) == S::ok);	//他の claim は見ない

	CHECK(check(Json::object({ { "aud", "anything" } })) == S::ok);	//audience 未指定なら値は見ない
	options.audience = kAudience;
	CHECK(check(Json::object({ { "aud", kAudience } })) == S::ok);
	CHECK(check(Json::object({ { "aud", std::string(kAudience) + "/" } })) == S::audience_mismatch);
	CHECK(check(Json::object()) == S::audience_mismatch);
	options.audience.reset();

	CHECK(check(Json::object({ { "iat", iso_time(kNow) } })) == S::ok);
	CHECK(check(Json::object({ { "iat", iso_time(kNow + 1) } })) == S::ok);
	CHECK(check(Json::object({ { "iat", iso_time(kNow + kPasetoMaxFutureSkewMs) } })) == S::ok);
	CHECK(check(Json::object({ { "iat", iso_time(kNow + kPasetoMaxFutureSkewMs + 1) } })) == S::issued_in_future);
	CHECK(check(Json::object({ { "iat", 1796906096 } })) == S::malformed_claim);
	CHECK(check(Json::object({ { "iat", "yesterday" } })) == S::malformed_claim);
	CHECK(check(Json::object({ { "iat", "1970-01-01T00:00:00Z" } })) == S::malformed_claim);	//getTime() が 0 は不正
	CHECK(check(Json::object({ { "iat", "2026-12-10T12:34:56" } })) == S::malformed_claim);	//地方時は受けない

	CHECK(check(Json::object({ { "nbf", iso_time(kNow) } })) == S::ok);
	CHECK(check(Json::object({ { "nbf", iso_time(kNow + kPasetoMaxFutureSkewMs) } })) == S::ok);
	CHECK(check(Json::object({ { "nbf", iso_time(kNow + kPasetoMaxFutureSkewMs + 1) } })) == S::not_yet_active);

	CHECK(check(Json::object({ { "exp", iso_time(kNow + 1) } })) == S::ok);
	CHECK(check(Json::object({ { "exp", iso_time(kNow) } })) == S::expired);
	CHECK(check(Json::object({ { "exp", iso_time(kNow - 1) } })) == S::expired);
	CHECK(check(Json::object({ { "exp", "2026-12-10T21:34:56.790+09:00" } })) == S::ok);
	CHECK(check(Json::object({ { "exp", nullptr } })) == S::malformed_claim);
	//iat が許す幅の中で先にあっても、exp の判定は変わらない
	CHECK(check(Json::object({ { "iat", iso_time(kNow + 1) }, { "exp", iso_time(kNow) } })) == S::expired);

	//時計の値が大きくても桁あふれせず、過去の iat として扱う
	options.now_ms = (std::numeric_limits<std::int64_t>::max)();
	CHECK(check(Json::object({ { "iat", "-271821-04-20T00:00:00Z" }, { "nbf", iso_time(kNow) } })) == S::ok);
}

TEST(paseto_claim_options_fail_closed, "PASETO claim: 時刻 0・空の audience の指定は設定不備としてどのトークンも通さず、時刻の省略は今の時計で検査する") {
	using S = PasetoClaimStatus;
	const Json no_iat = Json::object({ { "exp", "2100-01-01T00:00:00Z" } });

	//now_ms を 0 にすると 1970 年で検査され iat の無いトークンが期限切れにならないので、指定そのものを拒否する (npm paseto も now が 0 の Date を拒否する)
	PasetoClaimOptions zero_now;
	zero_now.now_ms = 0;
	CHECK(validate_paseto_claims(no_iat, zero_now) == S::invalid_options);
	zero_now.now_ms = -1;
	CHECK(validate_paseto_claims(no_iat, zero_now) == S::invalid_options);

	//空の audience は設定値の欠落とみなす。aud が空文字のトークンでも通さない
	PasetoClaimOptions empty_audience;
	empty_audience.now_ms = kNow;
	empty_audience.audience = std::string();
	CHECK(validate_paseto_claims(Json::object({ { "aud", "" } }), empty_audience) == S::invalid_options);
	CHECK(validate_paseto_claims(Json::object(), empty_audience) == S::invalid_options);

	//now_ms を省略すると検査の時点の時計を使う (2000 年に切れたトークンは今は期限切れ、2100 年まで有効なものは通る)
	const PasetoClaimOptions clock_now;
	CHECK(validate_paseto_claims(Json::object({ { "exp", "2000-01-01T00:00:00Z" } }), clock_now) == S::expired);
	CHECK(validate_paseto_claims(no_iat, clock_now) == S::ok);
	CHECK(validate_paseto_claims(Json::object({ { "iat", "2100-01-01T00:00:00Z" } }), clock_now) == S::issued_in_future);

	//verify でも同じく不成立になる (署名は正しい)
	PasetoVerifyOptions verify_zero = vector_options();
	verify_zero.now_ms = 0;
	CHECK(!paseto_v4_public_verify(k4S1, vector_key(), verify_zero));
	PasetoVerifyOptions verify_empty_audience = vector_options();
	verify_empty_audience.audience = std::string();
	CHECK(!paseto_v4_public_verify(k4S1, vector_key(), verify_empty_audience));
	PasetoKeyRing ring;
	ring.merge({ { "vector", vector_key() } });
	CHECK(!ring.verify_any(k4S1, verify_zero));
	CHECK(ring.verify_any(k4S1, vector_options()));
}

TEST(paseto_verify_official_vector, "PASETO: 公式ベクタは exp の直前まで通り、exp ちょうどから期限切れ") {
	PasetoVerifyOptions options = vector_options();
	const auto verified = paseto_v4_public_verify(k4S1, vector_key(), options);
	CHECK(verified && verified->payload.at("data").as_string() == "this is a signed message" && verified->footer.empty());

	options.now_ms = kVectorExpMs;
	CHECK(!paseto_v4_public_verify(k4S1, vector_key(), options));

	options = vector_options();
	options.implicit_assertion = kVectorAssertion;
	const auto s3 = paseto_v4_public_verify(k4S3, vector_key(), options);
	CHECK(s3 && s3->footer == kVectorFooter);
	options.audience = kAudience;	//公式ベクタには aud が無い
	CHECK(!paseto_v4_public_verify(k4S3, vector_key(), options));

	CHECK(!paseto_v4_public_verify("garbage", vector_key(), vector_options()));
}

TEST(paseto_verify_cernere_claims, "PASETO: Cernere と同じ形の claim を署名し、aud・期限・payload の形を検査する") {
	const PasetoVerifyOptions options = cernere_options();
	const std::string token = sign_claims(default_claims());
	const auto verified = paseto_v4_public_verify(token, vector_key(), options);
	CHECK(verified && verified->payload.at("sub").as_string() == "user-1");
	CHECK(verified && verified->payload.at("kind").as_string() == "user_for_project");
	CHECK(verified && verified->payload.at("displayName").as_string() == "山田");
	CHECK(!paseto_v4_public_verify(token, other_key(), options));

	const std::string valid_iat = iso_time(kNow - 1000);
	const std::string valid_exp = iso_time(kNow + 900000);
	CHECK(!paseto_v4_public_verify(sign_claims(cernere_claims("https://other.example", valid_iat, valid_exp)), vector_key(), options));
	CHECK(!paseto_v4_public_verify(sign_claims(Json::object({ { "sub", "user-1" }, { "exp", valid_exp } })), vector_key(), options));
	CHECK(!paseto_v4_public_verify(sign_claims(cernere_claims(kAudience, valid_iat, iso_time(kNow))), vector_key(), options));
	CHECK(paseto_v4_public_verify(sign_claims(cernere_claims(kAudience, valid_iat, iso_time(kNow + 1))), vector_key(), options));
	CHECK(paseto_v4_public_verify(sign_claims(cernere_claims(kAudience, iso_time(kNow + kPasetoMaxFutureSkewMs), valid_exp)), vector_key(), options));
	CHECK(!paseto_v4_public_verify(sign_claims(cernere_claims(kAudience, iso_time(kNow + kPasetoMaxFutureSkewMs + 1), valid_exp)), vector_key(), options));
	Json not_yet = default_claims();
	not_yet.set("nbf", iso_time(kNow + kPasetoMaxFutureSkewMs + 1));
	CHECK(!paseto_v4_public_verify(sign_claims(not_yet), vector_key(), options));

	//フッタは署名対象に入り、解析せずに返す
	const std::string with_footer = sign_v4_public(from_hex(kVectorSeed), default_claims().dump(), "{\"kid\":\"v1\"}");
	const auto footer = paseto_v4_public_verify(with_footer, vector_key(), options);
	CHECK(footer && footer->footer == "{\"kid\":\"v1\"}");
}

TEST(paseto_verify_payload_shape, "PASETO: 署名が正しくても JSON オブジェクトでない payload は通さない") {
	PasetoVerifyOptions options;
	options.now_ms = kNow;
	const std::string seed = from_hex(kVectorSeed);
	CHECK(!paseto_v4_public_verify(sign_v4_public(seed, "not json"), vector_key(), options));
	CHECK(!paseto_v4_public_verify(sign_v4_public(seed, "[1]"), vector_key(), options));
	CHECK(!paseto_v4_public_verify(sign_v4_public(seed, "\"text\""), vector_key(), options));
	CHECK(!paseto_v4_public_verify(sign_v4_public(seed, ""), vector_key(), options));
	//BOM は除かない (Node の JSON.parse(Buffer) も失敗する)
	CHECK(!paseto_v4_public_verify(sign_v4_public(seed, "\xEF\xBB\xBF{}"), vector_key(), options));

	//不正な UTF-8 は U+FFFD にして読む (Node の Buffer#toString と同じ)
	const auto replaced = paseto_v4_public_verify(sign_v4_public(seed, "{\"sub\":\"a\xff\"}"), vector_key(), options);
	CHECK(replaced && replaced->payload.at("sub").as_string() == "a\xEF\xBF\xBD");

	//入れ子の上限
	std::string deep;
	for (int i = 0; i < 20; ++i) deep += "{\"a\":";
	deep += "1";
	for (int i = 0; i < 20; ++i) deep += "}";
	const std::string deep_token = sign_v4_public(seed, deep);
	CHECK(!paseto_v4_public_verify(deep_token, vector_key(), options));
	options.max_json_depth = 64;
	CHECK(paseto_v4_public_verify(deep_token, vector_key(), options));
}

TEST(paseto_key_set_parse, "PASETO 鍵配布: Node の Buffer.from(s, 'base64') と同じく寛容に復号し、32 バイトの鍵だけを採る") {
	const std::string raw32(32, '\x07');
	const std::string key32 = base64_encode(raw32);	//"BwcH...Bwc="
	const std::string key31 = base64_encode(std::string(31, '\x07'));
	const Json body = Json::object({ { "keys", Json::array({
		Json::object({ { "kid", "v1" }, { "alg", "EdDSA" }, { "public_key", key32 }, { "current", true } }),
		Json::object({ { "kid", "short" }, { "public_key", key31 } }),
		Json::object({ { "kid", "bad" }, { "public_key", "***" } }),
		Json::object({ { "kid", "unpadded" }, { "public_key", key32.substr(0, key32.size() - 1) } }),
		Json::object({ { "kid", "wrapped" }, { "public_key", key32.substr(0, 20) + "\r\n" + key32.substr(20) } }),
		Json::object({ { "public_key", key32 } }),
		Json::object({ { "kid", "" }, { "public_key", key32 } }),
		Json::object({ { "kid", 5 }, { "public_key", key32 } }),
		Json::object({ { "kid", "nokey" } }),
		Json("not an object"),
		Json::object({ { "kid", "v2" }, { "public_key", base64url_encode(vector_key()) } }),
	}) } });
	const PasetoKeySet set = parse_paseto_key_set(body);
	//パディングの無い形・改行入り・URL 安全のアルファベットも、Node と同じく 32 バイトになれば採る
	CHECK_EQ(set.keys.size(), 4u);
	if (set.keys.size() == 4) {
		CHECK(set.keys[0].kid == "v1" && set.keys[0].key == raw32);
		CHECK(set.keys[1].kid == "unpadded" && set.keys[1].key == raw32);
		CHECK(set.keys[2].kid == "wrapped" && set.keys[2].key == raw32);
		CHECK(set.keys[3].kid == "v2" && set.keys[3].key == vector_key());
	}
	//復号して 32 バイトでない要素は、Node のログ "(length=<n>)" と同じ長さを添えて返す
	CHECK_EQ(set.skipped.size(), 2u);
	if (set.skipped.size() == 2) {
		CHECK(set.skipped[0].kid == "short" && set.skipped[0].decoded_length == 31u);
		CHECK(set.skipped[1].kid == "bad" && set.skipped[1].decoded_length == 0u);
	}

	CHECK(parse_paseto_key_set(Json::object()).keys.empty());
	CHECK(parse_paseto_key_set(Json::object({ { "keys", Json::object() } })).keys.empty());
	CHECK(parse_paseto_key_set(Json::object({ { "keys", "x" } })).keys.empty());
	CHECK(parse_paseto_key_set(Json::array()).keys.empty());

	Json many = Json::array();
	for (std::size_t i = 0; i < kPasetoMaxKeySetEntries; ++i) {
		many.push_back(Json::object({ { "kid", "k" + std::to_string(i) }, { "public_key", key32 } }));
	}
	CHECK_EQ(parse_paseto_key_set(Json::object({ { "keys", many } })).keys.size(), kPasetoMaxKeySetEntries);
	many.push_back(Json::object({ { "kid", "one-too-many" }, { "public_key", key32 } }));
	CHECK_THROWS(parse_paseto_key_set(Json::object({ { "keys", many } })));
}

TEST(paseto_key_ring_merge_verify, "PASETO 鍵集合: 全ての鍵を入れた順に試し、同じ kid は置き換えて消さない") {
	PasetoKeyRing ring;
	const PasetoVerifyOptions options = vector_options();
	CHECK_EQ(ring.size(), 0u);
	CHECK(!ring.verify_any(k4S1, options));	//鍵が無い間は全て不成立

	PasetoMergeResult result = ring.merge({ { "other", other_key() }, { "vector", vector_key() } });
	CHECK(result.added == 2 && result.replaced == 0 && result.rejected.empty());
	const auto verified = ring.verify_any(k4S1, options);
	CHECK(verified && verified->payload.at("data").as_string() == "this is a signed message");
	CHECK(!ring.verify_any("v4.local." + std::string(k4S1).substr(10), options));
	PasetoVerifyOptions expired = options;
	expired.now_ms = kVectorExpMs;
	CHECK(!ring.verify_any(k4S1, expired));

	result = ring.merge({ { "vector", other_key() } });
	CHECK(result.added == 0 && result.replaced == 1);
	CHECK_EQ(ring.size(), 2u);
	CHECK(!ring.verify_any(k4S1, options));
	result = ring.merge({ { "vector", vector_key() } });
	CHECK(result.replaced == 1);
	CHECK(ring.verify_any(k4S1, options));

	result = ring.merge({});
	CHECK_EQ(ring.size(), 2u);	//配布元から消えても消さない

	result = ring.merge({ { "short", std::string(31, 'x') }, { "", vector_key() }, { std::string(kPasetoMaxKidBytes + 1, 'k'), vector_key() } });
	CHECK(result.added == 0 && result.rejected.size() == 3);
	CHECK(result.rejected.size() == 3 && result.rejected[2].size() == kPasetoMaxKidBytes);
	CHECK_EQ(ring.size(), 2u);
}

TEST(paseto_key_ring_limit, "PASETO 鍵集合: kid の数は上限までで、満杯なら新しい kid だけを断る") {
	PasetoKeyRing ring(2);
	PasetoMergeResult result = ring.merge({ { "a", other_key() }, { "b", other_key() }, { "c", vector_key() } });
	CHECK(result.added == 2 && result.rejected.size() == 1 && result.rejected[0] == "c");
	CHECK_EQ(ring.size(), 2u);
	CHECK(!ring.verify_any(k4S1, vector_options()));
	result = ring.merge({ { "b", vector_key() } });	//既にある kid は満杯でも置き換えられる
	CHECK(result.replaced == 1 && result.rejected.empty());
	CHECK(ring.verify_any(k4S1, vector_options()));
}

TEST(paseto_key_ring_concurrent, "PASETO 鍵集合: 検証と追加を別スレッドから同時に行っても結果が揺れない") {
	PasetoKeyRing ring;
	ring.merge({ { "vector", vector_key() } });
	const PasetoVerifyOptions options = vector_options();
	const std::string other = other_key();
	const std::string token = k4S1;
	std::atomic<int> failures{ 0 };
	std::vector<std::thread> readers;
	for (int t = 0; t < 4; ++t) {
		readers.emplace_back([&] {
			for (int i = 0; i < 100; ++i) {
				if (!ring.verify_any(token, options)) ++failures;
			}
		});
	}
	std::thread writer([&] {
		for (int i = 0; i < 100; ++i) ring.merge({ { "k" + std::to_string(i), other } });
	});
	for (std::thread& reader : readers) reader.join();
	writer.join();
	CHECK_EQ(failures.load(), 0);
	CHECK_EQ(ring.size(), 101u);
}
