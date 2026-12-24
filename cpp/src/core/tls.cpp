// Domain: foundation-runtime
#include "portus/tls.hpp"

#include <stdexcept>
#include <string>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

namespace portus {

namespace {

//証明書チェーン・秘密鍵の PEM の上限。公開 CA のチェーンは数 KB
constexpr std::size_t kMaxPemBytes = 256 * 1024;
constexpr int kMaxChainCertificates = 16;

std::string tls_error(const char* what) {
	char buf[256] = "";
	const unsigned long code = ERR_get_error();
	if (code) ERR_error_string_n(code, buf, sizeof(buf));
	ERR_clear_error();
	return std::string("tls: ") + what + (code ? std::string(": ") + buf : std::string());
}

BIO* memory_bio(std::string_view pem, const char* what) {
	if (pem.empty() || pem.size() > kMaxPemBytes) throw std::invalid_argument(std::string("tls: ") + what + " is empty or too large");
	BIO* bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
	if (!bio) throw std::invalid_argument(tls_error("cannot read PEM"));
	return bio;
}

}

std::shared_ptr<const TlsServerContext> TlsServerContext::from_pem(std::string_view certificate_chain_pem, std::string_view private_key_pem) {
	SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
	if (!ctx) throw std::invalid_argument(tls_error("cannot create context"));
	std::shared_ptr<const TlsServerContext> holder(new TlsServerContext(ctx));
	SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
	//再交渉はさせない (TLS 1.2 の再交渉で接続ごとの CPU を使わせない)
	SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION | SSL_OP_CIPHER_SERVER_PREFERENCE);
	SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);

	BIO* certs = memory_bio(certificate_chain_pem, "certificate chain");
	X509* leaf = PEM_read_bio_X509(certs, nullptr, nullptr, nullptr);
	if (!leaf) {
		BIO_free(certs);
		throw std::invalid_argument(tls_error("certificate chain has no certificate"));
	}
	const int used = SSL_CTX_use_certificate(ctx, leaf);
	X509_free(leaf);
	if (used != 1) {
		BIO_free(certs);
		throw std::invalid_argument(tls_error("cannot use certificate"));
	}
	for (int count = 0;; ++count) {
		X509* extra = PEM_read_bio_X509(certs, nullptr, nullptr, nullptr);
		if (!extra) break;
		if (count >= kMaxChainCertificates || SSL_CTX_add0_chain_cert(ctx, extra) != 1) {
			X509_free(extra);
			BIO_free(certs);
			throw std::invalid_argument(tls_error("certificate chain is too long or invalid"));
		}
	}
	BIO_free(certs);
	ERR_clear_error();	//チェーンの終わりで PEM_read_bio_X509 が残す「もう無い」エラー

	BIO* key_bio = memory_bio(private_key_pem, "private key");
	EVP_PKEY* key = PEM_read_bio_PrivateKey(key_bio, nullptr, nullptr, nullptr);
	BIO_free(key_bio);
	if (!key) throw std::invalid_argument(tls_error("cannot read private key"));
	const int key_used = SSL_CTX_use_PrivateKey(ctx, key);
	EVP_PKEY_free(key);
	if (key_used != 1) throw std::invalid_argument(tls_error("cannot use private key"));
	if (SSL_CTX_check_private_key(ctx) != 1) throw std::invalid_argument(tls_error("private key does not match the certificate"));
	return holder;
}

TlsServerContext::~TlsServerContext() {
	SSL_CTX_free(ctx_);
}

}
