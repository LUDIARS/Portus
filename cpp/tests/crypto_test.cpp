// Domain: foundation-runtime
#include "portus/crypto.hpp"
#include "test.hpp"

#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <climits>
#include <cstring>
#include <memory>
#include <string>

using namespace portus;

namespace {

struct PkeyFree {
	void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
};
struct BioFree {
	void operator()(BIO* p) const { BIO_free_all(p); }
};
struct X509Free {
	void operator()(X509* p) const { X509_free(p); }
};
using Pkey = std::unique_ptr<EVP_PKEY, PkeyFree>;
using Bio = std::unique_ptr<BIO, BioFree>;
using Cert = std::unique_ptr<X509, X509Free>;

std::string from_hex(const std::string& text) {
	std::string out;
	if (!hex_decode(text, out)) testing::report_failure(__FILE__, __LINE__, "bad hex in test vector: " + text);
	return out;
}

Pkey generate_ed25519() {
	Pkey key(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"));
	if (!key) testing::report_failure(__FILE__, __LINE__, "Ed25519 key generation failed");
	return key;
}

std::string raw_public(EVP_PKEY* key) {
	std::string out(32, '\0');
	std::size_t len = out.size();
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
	if (EVP_PKEY_get_raw_public_key(key, reinterpret_cast<unsigned char*>(&out[0]), &len) != 1) {
		testing::report_failure(__FILE__, __LINE__, "raw public key export failed");
	}
	out.resize(len);
	return out;
}

Bio memory_bio() {
	return Bio(BIO_new(BIO_s_mem()));
}

std::string bio_text(BIO* bio) {
	char* data = nullptr;
	const long len = BIO_get_mem_data(bio, &data);
	return std::string(data, static_cast<std::size_t>(len));
}

std::string spki_pem(EVP_PKEY* key) {
	Bio bio = memory_bio();
	PEM_write_bio_PUBKEY(bio.get(), key);
	return bio_text(bio.get());
}

std::string pkcs8_pem(EVP_PKEY* key) {
	Bio bio = memory_bio();
	PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr);
	return bio_text(bio.get());
}

std::string encrypted_pkcs8_pem(EVP_PKEY* key) {
	Bio bio = memory_bio();
	PEM_write_bio_PKCS8PrivateKey(bio.get(), key, EVP_aes_256_cbc(), "passphrase", 10, nullptr, nullptr);
	return bio_text(bio.get());
}

//鍵自身で署名した X.509 証明書 (Ed25519 は署名にダイジェストを指定しない)
std::string certificate_pem(EVP_PKEY* key) {
	Cert cert(X509_new());
	X509_set_version(cert.get(), 2);
	ASN1_INTEGER_set(X509_get_serialNumber(cert.get()), 1);
	X509_gmtime_adj(X509_getm_notBefore(cert.get()), 0);
	X509_gmtime_adj(X509_getm_notAfter(cert.get()), 3600);
	X509_set_pubkey(cert.get(), key);
	X509_NAME* name = X509_get_subject_name(cert.get());
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
	X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("portus-test"), -1, -1, 0);
	X509_set_issuer_name(cert.get(), name);
	if (X509_sign(cert.get(), key, nullptr) <= 0) testing::report_failure(__FILE__, __LINE__, "certificate signing failed");
	Bio bio = memory_bio();
	PEM_write_bio_X509(bio.get(), cert.get());
	return bio_text(bio.get());
}

//PKCS#1 の "RSA PUBLIC KEY" ブロック
std::string pkcs1_rsa_pem(EVP_PKEY* rsa) {
	unsigned char* der = nullptr;
	const int len = i2d_PublicKey(rsa, &der);
	Bio bio = memory_bio();
	if (len <= 0) testing::report_failure(__FILE__, __LINE__, "PKCS#1 export failed");
	else PEM_write_bio(bio.get(), "RSA PUBLIC KEY", "", der, len);
	OPENSSL_free(der);
	return bio_text(bio.get());
}

}

TEST(ed25519_rfc8032_vectors, "Ed25519: RFC 8032 §7.1 の TEST 1〜3 を検証し、1 ビットの改ざんを拒否する") {
	struct Vector {
		const char* public_key;
		const char* message;
		const char* signature;
	};
	const Vector vectors[] = {
		{ "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
			"e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
		{ "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
			"92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
		{ "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
			"6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a" },
	};
	for (const Vector& v : vectors) {
		const std::string key = from_hex(v.public_key);
		const std::string message = from_hex(v.message);
		const std::string signature = from_hex(v.signature);
		CHECK(ed25519_verify(key, message, signature));

		std::string bad_signature = signature;
		bad_signature[10] = static_cast<char>(bad_signature[10] ^ 0x01);
		CHECK(!ed25519_verify(key, message, bad_signature));
		CHECK(!ed25519_verify(key, message + "x", signature));
		std::string bad_key = key;
		bad_key[0] = static_cast<char>(bad_key[0] ^ 0x01);
		CHECK(!ed25519_verify(bad_key, message, signature));
	}
	//別の TEST の鍵で検証しても通らない
	CHECK(!ed25519_verify(from_hex(vectors[1].public_key), from_hex(vectors[0].message), from_hex(vectors[0].signature)));
}

TEST(ed25519_length_checks, "Ed25519: 鍵 32 バイト・署名 64 バイト以外は検証せず false") {
	const std::string key = from_hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
	const std::string signature = from_hex(
		"e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
	CHECK(ed25519_verify(key, "", signature));
	CHECK(!ed25519_verify(key.substr(0, 31), "", signature));
	CHECK(!ed25519_verify(key + "x", "", signature));
	CHECK(!ed25519_verify(key, "", signature.substr(0, 63)));
	CHECK(!ed25519_verify(key, "", signature + "x"));
	CHECK(!ed25519_verify("", "", ""));
}

TEST(ed25519_pem_forms, "Ed25519 PEM: SPKI・X.509 証明書・PKCS#8 秘密鍵から同じ生の公開鍵を取り出す") {
	const Pkey key = generate_ed25519();
	const std::string expected = raw_public(key.get());
	CHECK_EQ(expected.size(), 32u);

	const auto from_spki = ed25519_public_from_pem(spki_pem(key.get()));
	CHECK(from_spki && *from_spki == expected);
	const auto from_cert = ed25519_public_from_pem(certificate_pem(key.get()));
	CHECK(from_cert && *from_cert == expected);
	const auto from_private = ed25519_public_from_pem(pkcs8_pem(key.get()));
	CHECK(from_private && *from_private == expected);

	//PEM の前後に説明文があっても読む (OpenSSL の PEM 読み取りと同じ)
	const auto with_text = ed25519_public_from_pem("gateway key\n" + spki_pem(key.get()) + "trailer\n");
	CHECK(with_text && *with_text == expected);
}

TEST(ed25519_pem_node_order, "Ed25519 PEM: Node と同じく PUBLIC KEY → RSA PUBLIC KEY → CERTIFICATE → 秘密鍵の順で最初に見つかった形に決める") {
	const Pkey a = generate_ed25519();
	const Pkey b = generate_ed25519();
	const std::string raw_b = raw_public(b.get());

	//証明書が前にあっても SPKI を先に探す
	const auto spki_first = ed25519_public_from_pem(certificate_pem(a.get()) + spki_pem(b.get()));
	CHECK(spki_first && *spki_first == raw_b);
	//秘密鍵が前にあっても証明書を先に探す
	const auto cert_first = ed25519_public_from_pem(pkcs8_pem(a.get()) + certificate_pem(b.get()));
	CHECK(cert_first && *cert_first == raw_b);

	//RSA PUBLIC KEY があればそこで決まり (RSA なので Ed25519 の証明書が続いても採らない)
	const Pkey rsa(EVP_RSA_gen(2048));
	CHECK(rsa != nullptr);
	CHECK(!ed25519_public_from_pem(pkcs1_rsa_pem(rsa.get()) + certificate_pem(b.get())));
	//SPKI が壊れていれば (Node は例外) 後ろの形を試さない
	const std::string broken_spki = "-----BEGIN PUBLIC KEY-----\nAAAA\n-----END PUBLIC KEY-----\n";
	CHECK(!ed25519_public_from_pem(broken_spki + certificate_pem(b.get())));
}

TEST(ed25519_pem_rejects, "Ed25519 PEM: Ed25519 以外の鍵・暗号化された秘密鍵・壊れた PEM・上限超過は nullopt") {
	const Pkey rsa(EVP_RSA_gen(2048));
	CHECK(rsa != nullptr);
	CHECK(!ed25519_public_from_pem(spki_pem(rsa.get())));
	CHECK(!ed25519_public_from_pem(pkcs8_pem(rsa.get())));
	CHECK(!ed25519_public_from_pem(pkcs1_rsa_pem(rsa.get())));

	const Pkey p256(EVP_EC_gen("P-256"));
	CHECK(p256 != nullptr);
	CHECK(!ed25519_public_from_pem(spki_pem(p256.get())));
	CHECK(!ed25519_public_from_pem(certificate_pem(p256.get())));

	const Pkey key = generate_ed25519();
	//パスフレーズは求めない (端末から読もうとして止まらない)
	CHECK(!ed25519_public_from_pem(encrypted_pkcs8_pem(key.get())));

	CHECK(!ed25519_public_from_pem(""));
	CHECK(!ed25519_public_from_pem("not a pem"));
	CHECK(!ed25519_public_from_pem("-----BEGIN PUBLIC KEY-----\n!!!!\n-----END PUBLIC KEY-----\n"));
	CHECK(!ed25519_public_from_pem(std::string(16, '\0')));

	const std::string pem = spki_pem(key.get());
	CHECK(ed25519_public_from_pem(pem));
	const std::string padded = pem + std::string(kPemMaxBytes - pem.size() + 1, '\n');
	CHECK_EQ(padded.size(), kPemMaxBytes + 1);
	CHECK(!ed25519_public_from_pem(padded));
}

TEST(constant_time_equal_cases, "定数時間比較: 内容と長さが同じときだけ true") {
	CHECK(constant_time_equal("", ""));
	CHECK(constant_time_equal("abc", "abc"));
	CHECK(constant_time_equal(std::string("a\0b", 3), std::string("a\0b", 3)));
	CHECK(!constant_time_equal("abc", "abd"));
	CHECK(!constant_time_equal("abc", "ab"));
	CHECK(!constant_time_equal("", "a"));
	CHECK(!constant_time_equal(std::string("a\0b", 3), std::string("a\0c", 3)));
}

TEST(base64url_strict_decode, "base64url の厳密復号: 正規形だけを受ける") {
	std::string out;
	CHECK(base64url_decode_strict("", out));
	CHECK(out.empty());
	CHECK(base64url_decode_strict("aGVsbG8", out));
	CHECK_EQ(out, "hello");
	CHECK(base64url_decode_strict("-_8", out));
	CHECK_EQ(out, std::string("\xfb\xff", 2));
	CHECK(base64url_decode_strict("AAAA", out));
	CHECK_EQ(out, std::string(3, '\0'));

	CHECK(!base64url_decode_strict("-_9", out));		//余りビットが 0 でない (緩い復号なら同じバイト列になる)
	CHECK(out.empty());
	CHECK(!base64url_decode_strict("aGVsbG8=", out));	//パディング不可
	CHECK(!base64url_decode_strict("+/8", out));		//標準のアルファベット
	CHECK(!base64url_decode_strict("a", out));			//長さが 4n+1
	CHECK(!base64url_decode_strict("aGVs bG8", out));	//空白
	CHECK(!base64url_decode_strict("aGVs\nbG8", out));
}

TEST(base64_lenient_decode, "寛容な base64 復号: Node の Buffer.from(s, 'base64') と同じく読み飛ばし、'=' で打ち切る") {
	CHECK_EQ(base64_decode_lenient(""), "");
	CHECK_EQ(base64_decode_lenient("aGVsbG8="), "hello");
	CHECK_EQ(base64_decode_lenient("BwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc="), std::string(32, '\x07'));
	CHECK_EQ(base64_decode_lenient("AA=="), std::string(1, '\0'));

	//パディングの不足・過多、両方のアルファベット、余りビットを許す
	CHECK_EQ(base64_decode_lenient("aGVsbG8"), "hello");
	CHECK_EQ(base64_decode_lenient("aGVsbG8=="), "hello");
	CHECK_EQ(base64_decode_lenient("aGVsbG9="), "hello");
	CHECK_EQ(base64_decode_lenient("+/8="), std::string("\xfb\xff", 2));
	CHECK_EQ(base64_decode_lenient("-_8"), std::string("\xfb\xff", 2));
	CHECK_EQ(base64_decode_lenient("QQ"), "A");

	//不明な文字 (空白・改行・記号・非 ASCII のバイト) は読み飛ばす
	CHECK_EQ(base64_decode_lenient("aGVs bG8="), "hello");
	CHECK_EQ(base64_decode_lenient("aGVs\r\nbG8="), "hello");
	CHECK_EQ(base64_decode_lenient("\xC3\xA9QQ"), "A");
	CHECK_EQ(base64_decode_lenient("***"), "");

	//'=' に出会ったら後ろは読まない。端数が 1 文字なら捨てる
	CHECK_EQ(base64_decode_lenient("aG=sbG8="), "h");
	CHECK_EQ(base64_decode_lenient("A==="), "");
	CHECK_EQ(base64_decode_lenient("===="), "");
	CHECK_EQ(base64_decode_lenient("a"), "");
	CHECK_EQ(base64_decode_lenient("aGVsb"), "hel");
}

TEST(hex_decode_cases, "16 進の復号: 偶数長の 16 進だけを受ける") {
	std::string out;
	CHECK(hex_decode("", out));
	CHECK(out.empty());
	CHECK(hex_decode("00ff7F", out));
	CHECK_EQ(out, std::string("\x00\xff\x7f", 3));
	CHECK_EQ(hex(out), "00ff7f");
	CHECK(!hex_decode("abc", out));
	CHECK(out.empty());
	CHECK(!hex_decode("zz", out));
	CHECK(!hex_decode("0g", out));
	CHECK(!hex_decode(" 00", out));
}

TEST(random_bytes_length, "乱数: 頼んだ長さだけ作り、OpenSSL の int に収まらない長さは確保の前に断る") {
	CHECK(random_bytes(0).empty());
	CHECK_EQ(random_bytes(32).size(), std::size_t{ 32 });
	CHECK(random_bytes(32) != random_bytes(32));
	CHECK_THROWS(random_bytes(static_cast<std::size_t>(INT_MAX) + 1));
}
