// Domain: foundation-runtime
#include "tls_certificate.hpp"

#include <cstddef>
#include <memory>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

namespace testing {

static std::string bio_text(BIO* bio) {
	char* data = nullptr;
	const long size = BIO_get_mem_data(bio, &data);
	std::string out(data, static_cast<std::size_t>(size > 0 ? size : 0));
	BIO_free(bio);
	return out;
}

namespace {

struct Free {
	void operator()(EVP_PKEY* key) const { EVP_PKEY_free(key); }
	void operator()(X509* certificate) const { X509_free(certificate); }
	void operator()(BIO* bio) const { BIO_free(bio); }
};
using Key = std::unique_ptr<EVP_PKEY, Free>;
using Certificate = std::unique_ptr<X509, Free>;
using Memory = std::unique_ptr<BIO, Free>;

void add_extension(X509* certificate, X509* issuer, int nid, const std::string& value) {
	X509V3_CTX v3;
	X509V3_set_ctx_nodb(&v3);
	X509V3_set_ctx(&v3, issuer, certificate, nullptr, nullptr, 0);
	X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, &v3, nid, value.c_str());
	X509_add_ext(certificate, extension, -1);
	X509_EXTENSION_free(extension);
}

//名前と公開鍵と期間だけを書いた、署名前の証明書 (P-256)
Certificate make_unsigned(EVP_PKEY* key, const char* name, long not_before, long not_after) {
	Certificate certificate(X509_new());
	X509_set_version(certificate.get(), 2);
	ASN1_INTEGER_set(X509_get_serialNumber(certificate.get()), 1);
	X509_gmtime_adj(X509_getm_notBefore(certificate.get()), not_before);
	X509_gmtime_adj(X509_getm_notAfter(certificate.get()), not_after);
	X509_set_pubkey(certificate.get(), key);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
	X509_NAME_add_entry_by_txt(X509_get_subject_name(certificate.get()), "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(name), -1, -1, 0);
	return certificate;
}

Pem pem_of(X509* certificate, EVP_PKEY* key) {
	BIO* certificate_bio = BIO_new(BIO_s_mem());
	PEM_write_bio_X509(certificate_bio, certificate);
	BIO* key_bio = BIO_new(BIO_s_mem());
	PEM_write_bio_PrivateKey(key_bio, key, nullptr, nullptr, 0, nullptr, nullptr);
	return Pem{ bio_text(certificate_bio), bio_text(key_bio) };
}

Key new_key() { return Key(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256")); }

}

Pem make_self_signed(const char* host, long not_before, long not_after) {
	const Key key = new_key();
	const Certificate certificate = make_unsigned(key.get(), host, not_before, not_after);
	X509_set_issuer_name(certificate.get(), X509_get_subject_name(certificate.get()));
	add_extension(certificate.get(), certificate.get(), NID_subject_alt_name, std::string("DNS:") + host);
	X509_sign(certificate.get(), key.get(), EVP_sha256());
	return pem_of(certificate.get(), key.get());
}

Pem make_authority(const char* name) {
	const Key key = new_key();
	const Certificate certificate = make_unsigned(key.get(), name, -60, 3600);
	X509_set_issuer_name(certificate.get(), X509_get_subject_name(certificate.get()));
	add_extension(certificate.get(), certificate.get(), NID_basic_constraints, "critical,CA:TRUE");
	add_extension(certificate.get(), certificate.get(), NID_key_usage, "critical,keyCertSign");
	X509_sign(certificate.get(), key.get(), EVP_sha256());
	return pem_of(certificate.get(), key.get());
}

Pem make_issued(const Pem& authority, const char* host, long not_before, long not_after) {
	const Memory issuer_bio(BIO_new_mem_buf(authority.certificate.data(), static_cast<int>(authority.certificate.size())));
	const Certificate issuer(PEM_read_bio_X509(issuer_bio.get(), nullptr, nullptr, nullptr));
	const Memory issuer_key_bio(BIO_new_mem_buf(authority.private_key.data(), static_cast<int>(authority.private_key.size())));
	const Key issuer_key(PEM_read_bio_PrivateKey(issuer_key_bio.get(), nullptr, nullptr, nullptr));
	const Key key = new_key();
	const Certificate certificate = make_unsigned(key.get(), host, not_before, not_after);
	X509_set_issuer_name(certificate.get(), X509_get_subject_name(issuer.get()));
	add_extension(certificate.get(), issuer.get(), NID_subject_alt_name, std::string("DNS:") + host);
	X509_sign(certificate.get(), issuer_key.get(), EVP_sha256());
	return pem_of(certificate.get(), key.get());
}

}
