// Domain: foundation-runtime
#include "portus/crypto.hpp"

#include <climits>
#include <memory>
#include <optional>
#include <stdexcept>

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/param_build.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/x509.h>

namespace portus {

namespace {

[[noreturn]] void fail(const char* what) {
	throw std::runtime_error(std::string("crypto: ") + what);
}

//OpenSSL の int の長さへ渡す。収まらない長さを static_cast だけで渡すと、短い長さや負の数に化けて一部だけが処理される
int int_length(std::size_t size) {
	if (size > static_cast<std::size_t>(INT_MAX)) fail("input too large");
	return static_cast<int>(size);
}

//OpenSSL のバイト列 (unsigned char) と std::string の間の読み替えは、次の 3 つだけで行う
const unsigned char* bytes(std::string_view s) {
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
	return reinterpret_cast<const unsigned char*>(s.data());
}

unsigned char* writable_bytes(std::string& s) {
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API が書き込むバイト型への読み替え (§C2.5)
	return reinterpret_cast<unsigned char*>(s.data());
}

std::string to_string(const unsigned char* data, std::size_t size) {
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL が書いたバイト型からの読み替え (§C2.5)
	return std::string(reinterpret_cast<const char*>(data), size);
}

template <class T, void (*Free)(T*)>
struct Deleter {
	void operator()(T* p) const { Free(p); }
};
using PkeyPtr = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using PkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX, EVP_PKEY_CTX_free>>;
using MdCtxPtr = std::unique_ptr<EVP_MD_CTX, Deleter<EVP_MD_CTX, EVP_MD_CTX_free>>;
using CipherCtxPtr = std::unique_ptr<EVP_CIPHER_CTX, Deleter<EVP_CIPHER_CTX, EVP_CIPHER_CTX_free>>;
using BnPtr = std::unique_ptr<BIGNUM, Deleter<BIGNUM, BN_clear_free>>;
using ParamBldPtr = std::unique_ptr<OSSL_PARAM_BLD, Deleter<OSSL_PARAM_BLD, OSSL_PARAM_BLD_free>>;
using ParamPtr = std::unique_ptr<OSSL_PARAM, Deleter<OSSL_PARAM, OSSL_PARAM_free>>;
using BioPtr = std::unique_ptr<BIO, Deleter<BIO, BIO_free_all>>;
using X509Ptr = std::unique_ptr<X509, Deleter<X509, X509_free>>;

//拒否した入力の解析失敗を OpenSSL のエラーキューに残さない (後で TLS などが読むエラーに紛れさせない)
class ErrorMark {
public:
	ErrorMark() { ERR_set_mark(); }
	~ErrorMark() { ERR_pop_to_mark(); }
	ErrorMark(const ErrorMark&) = delete;
	ErrorMark& operator=(const ErrorMark&) = delete;
};

//暗号化された PEM でもパスフレーズを求めない。既定のコールバックは端末から読もうとしてサーバを止めうる
int refuse_passphrase(char*, int, int, void*) {
	return -1;
}

BioPtr pem_bio(std::string_view pem) {
	//呼び出し側で kPemMaxBytes 以下に絞ってあるので int に収まる
	BioPtr bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
	if (!bio) fail("alloc failed");
	return bio;
}

//PEM_bytes_read_bio が確保した DER。写しの確保が例外で抜けても解放する
class DerBuffer {
public:
	DerBuffer() = default;
	~DerBuffer() {
		if (data_) OPENSSL_clear_free(data_, static_cast<std::size_t>(size_));
	}
	DerBuffer(const DerBuffer&) = delete;
	DerBuffer& operator=(const DerBuffer&) = delete;

	unsigned char** data_out() { return &data_; }
	long* size_out() { return &size_; }
	std::string copy() const { return to_string(data_, static_cast<std::size_t>(size_)); }

private:
	unsigned char* data_ = nullptr;
	long size_ = 0;
};

//name の PEM ブロック (他の名前のブロックは読み飛ばす) を DER にする。無ければ nullopt
std::optional<std::string> pem_block(std::string_view pem, const char* name) {
	BioPtr bio = pem_bio(pem);
	DerBuffer der;
	if (PEM_bytes_read_bio(der.data_out(), der.size_out(), nullptr, name, bio.get(), refuse_passphrase, nullptr) != 1) return std::nullopt;
	return der.copy();
}

//Node (crypto_keys の ParsePublicKeyPEM → ParsePrivateKey) と同じ順で鍵を読む。見つかった形の解析に失敗したら後ろの形は試さない
PkeyPtr read_pem_key(std::string_view pem) {
	if (const auto spki = pem_block(pem, PEM_STRING_PUBLIC)) {
		const unsigned char* p = bytes(*spki);
		return PkeyPtr(d2i_PUBKEY(nullptr, &p, static_cast<long>(spki->size())));
	}
	//PKCS#1 は RSA の形なので、読めても読めなくても Ed25519 にはならない
	if (pem_block(pem, PEM_STRING_RSA_PUBLIC)) return nullptr;
	if (const auto cert = pem_block(pem, PEM_STRING_X509)) {
		const unsigned char* p = bytes(*cert);
		X509Ptr x509(d2i_X509(nullptr, &p, static_cast<long>(cert->size())));
		return PkeyPtr(x509 ? X509_get_pubkey(x509.get()) : nullptr);
	}
	BioPtr bio = pem_bio(pem);
	return PkeyPtr(PEM_read_bio_PrivateKey(bio.get(), nullptr, refuse_passphrase, nullptr));
}

std::string digest(const EVP_MD* md, std::string_view data) {
	unsigned char out[EVP_MAX_MD_SIZE];
	unsigned int len = 0;
	if (EVP_Digest(data.data(), data.size(), out, &len, md, nullptr) != 1) fail("digest failed");
	return to_string(out, len);
}

//公開鍵 (必須) と秘密鍵 (任意) から EVP_PKEY を作る
PkeyPtr make_p256(std::string_view public_key, std::string_view private_key) {
	if (public_key.size() != 65 || public_key[0] != 0x04) fail("P-256 public key must be 65-byte uncompressed");
	if (!private_key.empty() && private_key.size() != 32) fail("P-256 private key must be 32 bytes");

	ParamBldPtr bld(OSSL_PARAM_BLD_new());
	BnPtr d;
	if (!bld) fail("alloc failed");
	OSSL_PARAM_BLD_push_utf8_string(bld.get(), OSSL_PKEY_PARAM_GROUP_NAME, "prime256v1", 0);
	OSSL_PARAM_BLD_push_octet_string(bld.get(), OSSL_PKEY_PARAM_PUB_KEY, public_key.data(), public_key.size());
	if (!private_key.empty()) {
		d.reset(BN_bin2bn(bytes(private_key), static_cast<int>(private_key.size()), nullptr));
		if (!d) fail("alloc failed");
		OSSL_PARAM_BLD_push_BN(bld.get(), OSSL_PKEY_PARAM_PRIV_KEY, d.get());
	}
	ParamPtr params(OSSL_PARAM_BLD_to_param(bld.get()));
	PkeyCtxPtr ctx(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
	if (!params || !ctx) fail("alloc failed");

	EVP_PKEY* raw = nullptr;
	if (EVP_PKEY_fromdata_init(ctx.get()) != 1
		|| EVP_PKEY_fromdata(ctx.get(), &raw, private_key.empty() ? EVP_PKEY_PUBLIC_KEY : EVP_PKEY_KEYPAIR, params.get()) != 1) {
		fail("invalid P-256 key");
	}
	return PkeyPtr(raw);
}

}

std::string random_bytes(std::size_t n) {
	const int length = int_length(n);
	std::string out(n, '\0');
	if (n > 0 && RAND_bytes(writable_bytes(out), length) != 1) fail("random failed");
	return out;
}

std::string sha1(std::string_view data) {
	return digest(EVP_sha1(), data);
}

std::string sha256(std::string_view data) {
	return digest(EVP_sha256(), data);
}

std::string hmac_sha256(std::string_view key, std::string_view data) {
	unsigned char out[EVP_MAX_MD_SIZE];
	unsigned int len = 0;
	if (!HMAC(EVP_sha256(), key.data(), int_length(key.size()), bytes(data), data.size(), out, &len)) fail("hmac failed");
	return to_string(out, len);
}

std::string hkdf_sha256(std::string_view salt, std::string_view ikm, std::string_view info, std::size_t length) {
	PkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr));
	std::string out(length, '\0');
	std::size_t len = length;
	if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1
		|| EVP_PKEY_CTX_set_hkdf_md(ctx.get(), EVP_sha256()) != 1
		|| EVP_PKEY_CTX_set1_hkdf_salt(ctx.get(), bytes(salt), int_length(salt.size())) != 1
		|| EVP_PKEY_CTX_set1_hkdf_key(ctx.get(), bytes(ikm), int_length(ikm.size())) != 1
		|| EVP_PKEY_CTX_add1_hkdf_info(ctx.get(), bytes(info), int_length(info.size())) != 1
		|| EVP_PKEY_derive(ctx.get(), writable_bytes(out), &len) != 1) {
		fail("hkdf failed");
	}
	return out;
}

std::string aes128gcm_encrypt(std::string_view key, std::string_view nonce, std::string_view plaintext) {
	if (key.size() != 16 || nonce.size() != 12) fail("aes128gcm needs 16-byte key and 12-byte nonce");
	const int plaintext_length = int_length(plaintext.size());
	CipherCtxPtr ctx(EVP_CIPHER_CTX_new());
	std::string out(plaintext.size() + 16, '\0');
	unsigned char* dst = writable_bytes(out);
	int len = 0;
	int tail = 0;
	if (!ctx || EVP_EncryptInit_ex(ctx.get(), EVP_aes_128_gcm(), nullptr, bytes(key), bytes(nonce)) != 1
		|| EVP_EncryptUpdate(ctx.get(), dst, &len, bytes(plaintext), plaintext_length) != 1
		|| EVP_EncryptFinal_ex(ctx.get(), dst + len, &tail) != 1
		|| EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, 16, dst + plaintext.size()) != 1) {
		fail("aes128gcm failed");
	}
	return out;
}

std::string p256_public_from_private(std::string_view private_key) {
	if (private_key.size() != 32) fail("P-256 private key must be 32 bytes");
	BnPtr d(BN_bin2bn(bytes(private_key), 32, nullptr));
	EC_GROUP* group = EC_GROUP_new_by_curve_name(NID_X9_62_prime256v1);
	EC_POINT* point = group ? EC_POINT_new(group) : nullptr;
	std::string out(65, '\0');
	const bool ok = d && point
		&& EC_POINT_mul(group, point, d.get(), nullptr, nullptr, nullptr) == 1
		&& EC_POINT_point2oct(group, point, POINT_CONVERSION_UNCOMPRESSED, writable_bytes(out), 65, nullptr) == 65;
	EC_POINT_free(point);
	EC_GROUP_free(group);
	if (!ok) fail("invalid P-256 private key");
	return out;
}

P256KeyPair p256_generate() {
	PkeyPtr key(EVP_EC_gen("P-256"));
	if (!key) fail("key generation failed");

	BIGNUM* raw = nullptr;
	if (EVP_PKEY_get_bn_param(key.get(), OSSL_PKEY_PARAM_PRIV_KEY, &raw) != 1) fail("key export failed");
	BnPtr d(raw);

	P256KeyPair pair;
	pair.private_key.assign(32, '\0');
	if (BN_bn2binpad(d.get(), writable_bytes(pair.private_key), 32) != 32) fail("key export failed");
	pair.public_key = p256_public_from_private(pair.private_key);
	return pair;
}

std::string p256_ecdh(const P256KeyPair& own, std::string_view peer_public) {
	PkeyPtr key = make_p256(own.public_key, own.private_key);
	PkeyPtr peer = make_p256(peer_public, std::string_view());
	PkeyCtxPtr ctx(EVP_PKEY_CTX_new(key.get(), nullptr));
	std::string out(32, '\0');
	std::size_t len = out.size();
	if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1
		|| EVP_PKEY_derive_set_peer(ctx.get(), peer.get()) != 1
		|| EVP_PKEY_derive(ctx.get(), writable_bytes(out), &len) != 1 || len != 32) {
		fail("ecdh failed");
	}
	return out;
}

std::string p256_sign_sha256(const P256KeyPair& key, std::string_view message) {
	PkeyPtr pkey = make_p256(key.public_key, key.private_key);
	MdCtxPtr ctx(EVP_MD_CTX_new());
	unsigned char der[128];
	std::size_t der_len = sizeof(der);
	if (!ctx || EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) != 1
		|| EVP_DigestSign(ctx.get(), der, &der_len, bytes(message), message.size()) != 1) {
		fail("sign failed");
	}

	//DER (r, s) を JWS が使う固定長の r || s にする
	const unsigned char* p = der;
	ECDSA_SIG* sig = d2i_ECDSA_SIG(nullptr, &p, static_cast<long>(der_len));
	if (!sig) fail("sign failed");
	std::string out(64, '\0');
	unsigned char* dst = writable_bytes(out);
	const bool ok = BN_bn2binpad(ECDSA_SIG_get0_r(sig), dst, 32) == 32 && BN_bn2binpad(ECDSA_SIG_get0_s(sig), dst + 32, 32) == 32;
	ECDSA_SIG_free(sig);
	if (!ok) fail("sign failed");
	return out;
}

bool p256_verify_sha256(std::string_view public_key, std::string_view message, std::string_view signature) {
	if (signature.size() != 64) return false;
	PkeyPtr pkey = make_p256(public_key, std::string_view());

	ECDSA_SIG* sig = ECDSA_SIG_new();
	BIGNUM* r = BN_bin2bn(bytes(signature), 32, nullptr);
	BIGNUM* s = BN_bin2bn(bytes(signature) + 32, 32, nullptr);
	if (!sig || !r || !s || ECDSA_SIG_set0(sig, r, s) != 1) {
		ECDSA_SIG_free(sig);
		fail("alloc failed");
	}
	unsigned char* der = nullptr;
	const int der_len = i2d_ECDSA_SIG(sig, &der);
	ECDSA_SIG_free(sig);
	if (der_len <= 0) return false;

	MdCtxPtr ctx(EVP_MD_CTX_new());
	const bool ok = ctx && EVP_DigestVerifyInit(ctx.get(), nullptr, EVP_sha256(), nullptr, pkey.get()) == 1
		&& EVP_DigestVerify(ctx.get(), der, static_cast<std::size_t>(der_len), bytes(message), message.size()) == 1;
	OPENSSL_free(der);
	return ok;
}

bool ed25519_verify(std::string_view public_key, std::string_view message, std::string_view signature) {
	if (public_key.size() != 32 || signature.size() != 64) return false;
	const ErrorMark mark;
	PkeyPtr key(EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, bytes(public_key), public_key.size()));
	MdCtxPtr ctx(EVP_MD_CTX_new());
	if (!key || !ctx) fail("alloc failed");
	//Ed25519 はメッセージを丸ごと渡す一括形式だけを持つので、ダイジェストは指定しない
	return EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1
		&& EVP_DigestVerify(ctx.get(), bytes(signature), signature.size(), bytes(message), message.size()) == 1;
}

std::optional<std::string> ed25519_public_from_pem(std::string_view pem) {
	if (pem.empty() || pem.size() > kPemMaxBytes) return std::nullopt;
	const ErrorMark mark;
	PkeyPtr key = read_pem_key(pem);
	if (!key || EVP_PKEY_is_a(key.get(), "ED25519") != 1) return std::nullopt;
	std::string out(32, '\0');
	std::size_t len = out.size();
	if (EVP_PKEY_get_raw_public_key(key.get(), writable_bytes(out), &len) != 1 || len != 32) return std::nullopt;
	return out;
}

Ed25519PemPair ed25519_generate_pem() {
	const PkeyPtr key(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"));
	if (!key) fail("Ed25519 key generation failed");
	const auto written = [](const BioPtr& bio, int ok) {
		char* data = nullptr;
		const long size = ok == 1 ? BIO_get_mem_data(bio.get(), &data) : 0;
		if (size <= 0) fail("cannot write a key as PEM");
		return std::string(data, static_cast<std::size_t>(size));
	};
	//秘密鍵の側は、解放するときに中身を消すメモリに書く
	const BioPtr secret(BIO_new(BIO_s_secmem()));
	const BioPtr open(BIO_new(BIO_s_mem()));
	if (!secret || !open) fail("alloc failed");
	Ed25519PemPair pair;
	pair.private_key = written(secret, PEM_write_bio_PKCS8PrivateKey(secret.get(), key.get(), nullptr, nullptr, 0, nullptr, nullptr));
	pair.public_key = written(open, PEM_write_bio_PUBKEY(open.get(), key.get()));
	return pair;
}

bool constant_time_equal(std::string_view a, std::string_view b) {
	if (a.size() != b.size()) return false;
	if (a.empty()) return true;
	return CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

}
