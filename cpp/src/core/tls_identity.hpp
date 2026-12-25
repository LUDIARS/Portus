// Domain: foundation-runtime
#pragma once
//証明書と秘密鍵の PEM を SSL_CTX へ入れる (src 内部専用)。待ち受けの TLS と、相互認証の TLS が同じものを使う
#include <memory>
#include <string_view>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/x509.h>

struct ssl_ctx_st;

namespace portus {

struct OpensslFree {
	void operator()(BIO* p) const noexcept { BIO_free(p); }
	void operator()(X509* p) const noexcept { X509_free(p); }
	void operator()(EVP_PKEY* p) const noexcept { EVP_PKEY_free(p); }
	void operator()(unsigned char* p) const noexcept { OPENSSL_free(p); }
};
template <class T>
using OpensslPtr = std::unique_ptr<T, OpensslFree>;

//PEM を読むための BIO。空か大きすぎるなら std::invalid_argument。pem は借用で、戻り値より長く生かす
OpensslPtr<BIO> tls_pem_bio(std::string_view pem, const char* what);
//先頭の証明書。読めなければ std::invalid_argument
OpensslPtr<X509> tls_read_leaf(BIO& bio);

//葉の証明書・中間 CA・秘密鍵を入れ、対になっていることを確かめる。だめなら std::invalid_argument (理由に鍵の中身は入れない)
void tls_use_identity(ssl_ctx_st& ctx, std::string_view certificate_chain_pem, std::string_view private_key_pem);

}
