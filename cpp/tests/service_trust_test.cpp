// Domain: service-access
#include "portus/service_trust.hpp"

#include <functional>
#include <string>

#include "paseto_sign.hpp"
#include "portus/crypto.hpp"
#include "portus/tls_mutual.hpp"
#include "portus/util.hpp"
#include "test.hpp"

#include <openssl/evp.h>
#include <openssl/pem.h>

using namespace portus;

namespace {

constexpr std::int64_t kNow = 1796906096789;	//2026-12-10T12:34:56.789Z
const std::string kAlphaKey(64, 'a');
const std::string kBetaKey(64, 'b');
const std::string kOldKey(64, 'd');
const std::string kAuthorityKey(64, 'c');
//paseto-standard/test-vectors の v4.json の鍵 (公開されている試験用)
const char* const kSeed = "b4cbfb43df4ce210727d953e4a713307fa19bb7d9f85041438d9e11b942a3774";
const char* const kPublic = "1eb9dbbbbc047c03fd70604e0071f0987e16b28b757225c11f00415d0e20b1a2";

std::string from_hex(const std::string& text) {
	std::string out;
	CHECK(hex_decode(text, out));
	return out;
}

Json peer(const char* service, Json::Array keys, int generation, bool inbound, bool outbound) {
	return Json::object({ { "service", service }, { "keys", std::move(keys) }, { "generation", generation }, { "inbound", inbound }, { "outbound", outbound },
		{ "scopes", Json::array({ "schedule:read" }) } });
}

Json register_body() {
	return Json::object({ { "revision", "r1" },
		{ "signingKeys", Json::array({ Json::object({ { "kid", "v1" }, { "publicKey", base64_encode(from_hex(kPublic)) } }) }) },
		{ "peers", Json::array({ peer("alpha", { kAlphaKey, kOldKey }, 3, true, false), peer("beta", { kBetaKey }, 1, false, true) }) } });
}

Json claims() {
	return Json::object({ { "kind", "service" }, { "sub", "alpha" }, { "aud", "me" }, { "cnf", Json::object({ { "spki", kAlphaKey } }) }, { "gen", 3 },
		{ "iat", iso_time(kNow - 1000) }, { "exp", iso_time(kNow + 900000) } });
}

struct Fixture {
	ServiceTrust trust{ "me", ServicePeer{ "authority", { kAuthorityKey } } };
	Fixture() { CHECK(trust.replace(*parse_service_register(register_body()))); }
	bool accepts(const Json& payload, const std::string& service = "alpha", const std::string& key = kAlphaKey) const {
		return trust.accepts({ testing::sign_v4_public(from_hex(kSeed), payload.dump()), service, key }, kNow);
	}
	bool accepts_with(const char* claim, Json value) const {
		Json changed = claims();
		changed.set(claim, std::move(value));
		return accepts(changed);
	}
};

}

TEST(service_trust_keys, "サービスの照合: 登録した鍵からサービスを引き、認証局は一覧の前から分かる") {
	ServiceTrust trust("me", ServicePeer{ "authority", { kAuthorityKey } });
	CHECK_EQ(trust.service_for_key(kAuthorityKey).value_or(""), "authority");
	CHECK(!trust.service_for_key(kAlphaKey));
	CHECK(trust.may_call("authority"));
	CHECK(trust.replace(*parse_service_register(register_body())));
	CHECK_EQ(trust.service_for_key(kAuthorityKey).value_or(""), "authority");
	CHECK_EQ(trust.service_for_key(kAlphaKey).value_or(""), "alpha");
	CHECK_EQ(trust.service_for_key(kOldKey).value_or(""), "alpha");
	CHECK_EQ(trust.service_for_key(kBetaKey).value_or(""), "beta");
	CHECK(!trust.service_for_key(std::string(64, 'e')));
	CHECK_EQ(trust.revision(), "r1");
	CHECK(trust.may_call("beta") && !trust.may_call("alpha") && !trust.may_call("gamma"));
	CHECK(trust.has_scope("alpha", "schedule:read") && !trust.has_scope("alpha", "schedule:write") && !trust.has_scope("gamma", "schedule:read"));
}

TEST(service_trust_accepts, "サービスの照合: 署名・期限・宛先・呼び出し元・鍵・世代・向きが全部合う要求だけを通す") {
	const Fixture f;
	CHECK(f.accepts(claims()));
	CHECK(!f.accepts_with("kind", "user_for_project"));
	CHECK(!f.accepts_with("aud", "beta"));
	CHECK(!f.accepts_with("sub", "beta"));
	CHECK(!f.accepts_with("cnf", Json::object({ { "spki", kOldKey } })));
	CHECK(!f.accepts_with("cnf", nullptr));
	CHECK(!f.accepts_with("gen", 2));
	CHECK(!f.accepts_with("gen", "3"));
	CHECK(!f.accepts_with("exp", iso_time(kNow)));
	CHECK(!f.accepts_with("exp", nullptr));
	CHECK(!f.accepts_with("iat", iso_time(kNow + 60000)));
	//ほかのサービスの接続で、盗んだ token を使う
	CHECK(!f.accepts(claims(), "beta", kBetaKey));
	CHECK(!f.accepts(claims(), "alpha", kOldKey));
	//呼ぶ向きを認めていない相手
	Json from_beta = claims();
	from_beta.set("sub", "beta");
	from_beta.set("cnf", Json::object({ { "spki", kBetaKey } }));
	from_beta.set("gen", 1);
	CHECK(!f.accepts(from_beta, "beta", kBetaKey));
	//別の鍵の署名、壊れた文字列
	CHECK(!f.trust.accepts({ testing::sign_v4_public(std::string(32, 'x'), claims().dump()), "alpha", kAlphaKey }, kNow));
	CHECK(!f.trust.accepts({ "", "alpha", kAlphaKey }, kNow));
	CHECK(!f.trust.accepts({ "v4.public.", "alpha", kAlphaKey }, kNow));
}

TEST(service_trust_revocation, "サービスの照合: 一覧を差し替えると、外れた鍵・上がった世代・消えた相手がすぐ効く") {
	Fixture f;
	Json next = register_body();
	next.set("peers", Json::array({ peer("alpha", { kAlphaKey }, 4, true, false) }));
	CHECK(f.trust.replace(*parse_service_register(next)));
	CHECK(!f.accepts(claims()));
	CHECK(f.accepts_with("gen", 4));
	CHECK(!f.trust.service_for_key(kOldKey) && !f.trust.service_for_key(kBetaKey));
	next.set("peers", Json::array({ peer("alpha", { kOldKey }, 4, true, false) }));
	CHECK(f.trust.replace(*parse_service_register(next)));
	CHECK(!f.accepts_with("gen", 4));
	next.set("peers", Json::array());
	CHECK(f.trust.replace(*parse_service_register(next)));
	CHECK(!f.accepts_with("gen", 4));
}

TEST(service_trust_register_shape, "サービスの照合: 形の違う一覧と、自分や認証局を名乗る相手は、前の一覧のまま断る") {
	const auto refused = [](const std::function<void(Json&)>& change) {
		Json body = register_body();
		change(body);
		return !parse_service_register(body);
	};
	CHECK(!refused([](Json& body) { body.set("later", 1); }));
	CHECK(refused([](Json& body) { body = Json("text"); }));
	CHECK(refused([](Json& body) { body.set("revision", ""); }));
	CHECK(refused([](Json& body) { body.set("signingKeys", nullptr); }));
	CHECK(refused([](Json& body) { body.set("signingKeys", Json::array({ Json::object({ { "kid", "v1" }, { "publicKey", "AAAA" } }) })); }));
	CHECK(refused([](Json& body) { body.set("peers", Json::array({ peer("alpha", { "short" }, 1, true, true) })); }));
	CHECK(refused([](Json& body) { body.set("peers", Json::array({ peer("alpha", { std::string(64, 'A') }, 1, true, true) })); }));
	CHECK(refused([](Json& body) { body.set("peers", Json::array({ peer("alpha", {}, -1, true, true) })); }));
	CHECK(refused([](Json& body) { body.set("peers", Json::array({ peer("alpha", {}, 1, true, true), peer("alpha", {}, 1, true, true) })); }));
	CHECK(refused([](Json& body) { body.set("peers", Json::array({ peer("alpha", { kAlphaKey }, 1, true, true), peer("beta", { kAlphaKey }, 1, true, true) })); }));

	Fixture f;
	for (const Json& impostor : { peer("me", { kBetaKey }, 1, true, true), peer("authority", { kBetaKey }, 1, true, true), peer("gamma", { kAuthorityKey }, 1, true, true) }) {
		Json body = register_body();
		body.set("revision", "r2");
		body.set("peers", Json::array({ impostor }));
		CHECK(!f.trust.replace(*parse_service_register(body)));
	}
	CHECK_EQ(f.trust.revision(), "r1");
	CHECK(f.accepts(claims()));
}

TEST(tls_self_signed, "自己署名の証明書: Ed25519 の鍵から作り、指紋は公開鍵だけの PEM と同じになる") {
	EVP_PKEY* key = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
	const auto text = [](const std::function<void(BIO*)>& write) {
		BIO* bio = BIO_new(BIO_s_mem());
		write(bio);
		char* data = nullptr;
		const long size = BIO_get_mem_data(bio, &data);
		std::string out(data, static_cast<std::size_t>(size));
		BIO_free(bio);
		return out;
	};
	const std::string private_pem = text([&](BIO* bio) { PEM_write_bio_PrivateKey(bio, key, nullptr, nullptr, 0, nullptr, nullptr); });
	const std::string public_pem = text([&](BIO* bio) { PEM_write_bio_PUBKEY(bio, key); });
	EVP_PKEY_free(key);

	const std::string certificate = tls_self_signed(private_pem);
	const auto fingerprint = tls_key_sha256(certificate);
	CHECK(fingerprint && fingerprint->size() == 64);
	CHECK(fingerprint == tls_public_key_sha256(public_pem));
	CHECK(fingerprint == tls_key_sha256(tls_self_signed(private_pem)));
	const auto created = TlsMutualContext::create(TlsRole::server, { certificate, private_pem, "test/1", [](const TlsPeerView&) { return std::string("x"); } });
	CHECK(created.context != nullptr);

	CHECK(!tls_public_key_sha256(private_pem) && !tls_public_key_sha256("") && !tls_public_key_sha256(certificate));
	CHECK_THROWS(tls_self_signed(public_pem));
	CHECK_THROWS(tls_self_signed(""));
}
