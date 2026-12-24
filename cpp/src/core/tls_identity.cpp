// Domain: foundation-runtime
#include "tls_identity.hpp"

#include <stdexcept>
#include <string>

#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>

#include "tls_client.hpp"

namespace portus {

namespace {

//証明書チェーン・秘密鍵の PEM の上限。公開 CA のチェーンは数 KB
constexpr std::size_t kMaxPemBytes = 256 * 1024;
constexpr int kMaxChainCertificates = 16;

//合言葉つきの鍵でも、端末へ聞きに行かずに失敗させる
int no_passphrase(char*, int, int, void*) {
	return -1;
}

[[noreturn]] void refuse(const char* what) {
	throw std::invalid_argument(tls_error_text(what));
}

}

OpensslPtr<BIO> tls_pem_bio(std::string_view pem, const char* what) {
	if (pem.empty() || pem.size() > kMaxPemBytes) throw std::invalid_argument(std::string("tls: ") + what + " is empty or too large");
	OpensslPtr<BIO> bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
	if (!bio) refuse("cannot read PEM");
	return bio;
}

OpensslPtr<X509> tls_read_leaf(BIO& bio) {
	OpensslPtr<X509> leaf(PEM_read_bio_X509(&bio, nullptr, no_passphrase, nullptr));
	if (!leaf) refuse("certificate chain has no certificate");
	return leaf;
}

void tls_use_identity(ssl_ctx_st& ctx, std::string_view certificate_chain_pem, std::string_view private_key_pem) {
	const OpensslPtr<BIO> certs = tls_pem_bio(certificate_chain_pem, "certificate chain");
	if (SSL_CTX_use_certificate(&ctx, tls_read_leaf(*certs).get()) != 1) refuse("cannot use certificate");
	for (int count = 0;; ++count) {
		OpensslPtr<X509> extra(PEM_read_bio_X509(certs.get(), nullptr, no_passphrase, nullptr));
		if (!extra) break;
		if (count >= kMaxChainCertificates || SSL_CTX_add1_chain_cert(&ctx, extra.get()) != 1) refuse("certificate chain is too long or invalid");
	}
	ERR_clear_error();	//チェーンの終わりで PEM_read_bio_X509 が残す「もう無い」エラー

	const OpensslPtr<BIO> key_bio = tls_pem_bio(private_key_pem, "private key");
	const OpensslPtr<EVP_PKEY> key(PEM_read_bio_PrivateKey(key_bio.get(), nullptr, no_passphrase, nullptr));
	if (!key) refuse("cannot read private key");
	if (SSL_CTX_use_PrivateKey(&ctx, key.get()) != 1) refuse("cannot use private key");
	if (SSL_CTX_check_private_key(&ctx) != 1) refuse("private key does not match the certificate");
}

}
