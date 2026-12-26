// Domain: foundation-runtime
#include "portus/tls_mutual.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>

#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include "portus/crypto.hpp"
#include "tls_client.hpp"
#include "tls_identity.hpp"

namespace portus {

namespace {

constexpr long kDaySeconds = 24L * 60 * 60;
constexpr int kLifetimeDays = 3650;
constexpr int kSerialBits = 159;	//RFC 5280 の 20 バイトに収まる、正の乱数

[[noreturn]] void refuse(const char* what) {
	throw std::invalid_argument(tls_error_text(what));
}

int no_passphrase(char*, int, int, void*) {
	return -1;
}

struct FreeNumber {
	void operator()(BIGNUM* number) const noexcept { BN_free(number); }
};

struct FreeName {
	void operator()(X509_NAME* name) const noexcept { X509_NAME_free(name); }
};

bool fill(X509& certificate, EVP_PKEY& key) {
	const std::unique_ptr<BIGNUM, FreeNumber> serial(BN_new());
	//証明書の中の名前は OpenSSL 4 では書き換えられない。自分の名前を作って写す
	const std::unique_ptr<X509_NAME, FreeName> name(X509_NAME_new());
	//名前は誰も読まない。相手は鍵の指紋で決まる
	constexpr unsigned char kName[] = "ludiars-service";
	return serial && name && BN_rand(serial.get(), kSerialBits, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY) == 1
		&& BN_to_ASN1_INTEGER(serial.get(), X509_get_serialNumber(&certificate)) != nullptr
		&& X509_set_version(&certificate, 2) == 1
		//相手の時計が少し遅れていても、有効期間の内に入るようにする
		&& X509_gmtime_adj(X509_getm_notBefore(&certificate), -kDaySeconds) != nullptr
		&& X509_time_adj_ex(X509_getm_notAfter(&certificate), kLifetimeDays, 0, nullptr) != nullptr
		&& X509_NAME_add_entry_by_txt(name.get(), "CN", MBSTRING_ASC, kName, static_cast<int>(sizeof(kName) - 1), -1, 0) == 1
		&& X509_set_subject_name(&certificate, name.get()) == 1
		&& X509_set_issuer_name(&certificate, name.get()) == 1
		&& X509_set_pubkey(&certificate, &key) == 1
		&& X509_sign(&certificate, &key, nullptr) > 0;	//Ed25519 はハッシュを別に選ばない
}

}

std::string tls_self_signed(std::string_view private_key_pem) {
	const OpensslPtr<BIO> source = tls_pem_bio(private_key_pem, "private key");
	const OpensslPtr<EVP_PKEY> key(PEM_read_bio_PrivateKey(source.get(), nullptr, no_passphrase, nullptr));
	if (!key) refuse("cannot read private key");
	if (EVP_PKEY_get_base_id(key.get()) != EVP_PKEY_ED25519) throw std::invalid_argument("tls: the private key is not Ed25519");
	const OpensslPtr<X509> certificate(X509_new());
	if (!certificate || !fill(*certificate, *key)) refuse("cannot make a certificate");
	const OpensslPtr<BIO> out(BIO_new(BIO_s_mem()));
	if (!out || PEM_write_bio_X509(out.get(), certificate.get()) != 1) refuse("cannot write a certificate");
	char* data = nullptr;
	const long size = BIO_get_mem_data(out.get(), &data);
	return std::string(data, static_cast<std::size_t>(std::max(size, 0L)));
}

std::optional<std::string> tls_public_key_sha256(std::string_view public_key_pem) {
	OpensslPtr<BIO> source;
	try {
		source = tls_pem_bio(public_key_pem, "public key");
	} catch (const std::invalid_argument&) {
		return std::nullopt;
	}
	const OpensslPtr<EVP_PKEY> key(PEM_read_bio_PUBKEY(source.get(), nullptr, no_passphrase, nullptr));
	ERR_clear_error();
	if (!key) return std::nullopt;
	unsigned char* encoded = nullptr;
	const int size = i2d_PUBKEY(key.get(), &encoded);
	const OpensslPtr<unsigned char> der(encoded);
	if (size <= 0) return std::nullopt;
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): DER のバイト列を文字列として見る (§C2.5)
	return hex(sha256(std::string_view(reinterpret_cast<const char*>(encoded), static_cast<std::size_t>(size))));
}

}
