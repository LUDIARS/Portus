// Domain: foundation-runtime
#include "tls_client.hpp"

#include <mutex>
#include <stdexcept>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

namespace portus {

namespace {

//既定の CA。Linux などは OS の CA ファイル / ディレクトリ (SSL_CERT_FILE / SSL_CERT_DIR で差し替え可)
int load_default_ca(SSL_CTX* ctx) {
	if (SSL_CTX_set_default_verify_paths(ctx) != 1) return 0;
#if defined(_WIN32) && OPENSSL_VERSION_NUMBER >= 0x30200000L
	//Windows の既定パスはビルド時の OPENSSLDIR (たいてい存在しない) を指すだけで、OS の証明書ストアは見ない。
	//  そのままだと公開サーバへの https がすべて検証失敗になるので、OpenSSL 3.2 からの Windows ストア (ROOT) を足す
	if (SSL_CTX_load_verify_store(ctx, "org.openssl.winstore://") != 1) return 0;
#endif
	return 1;
}

std::shared_ptr<SSL_CTX> new_context(const std::string& ca_file) {
	std::shared_ptr<SSL_CTX> ctx(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
	if (!ctx) throw std::runtime_error("tls: cannot create context");
	SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION);
	SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
	const int ok = ca_file.empty() ? load_default_ca(ctx.get()) : SSL_CTX_load_verify_locations(ctx.get(), ca_file.c_str(), nullptr);
	ERR_clear_error();
	if (ok != 1) throw std::runtime_error("tls: cannot load CA certificates");
	return ctx;
}

}

std::shared_ptr<ssl_ctx_st> tls_client_context(const std::string& ca_file) {
	if (!ca_file.empty()) return new_context(ca_file);
	static std::once_flag once;
	static std::shared_ptr<SSL_CTX> shared;
	std::call_once(once, [] { shared = new_context(""); });
	return shared;
}

bool tls_expect_host(ssl_st* ssl, const std::string& host) {
	ASN1_OCTET_STRING* address = a2i_IPADDRESS(host.c_str());
	if (address) {
		ASN1_OCTET_STRING_free(address);
		return X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host.c_str()) == 1;
	}
	ERR_clear_error();
	return SSL_set_tlsext_host_name(ssl, host.c_str()) == 1 && SSL_set1_host(ssl, host.c_str()) == 1;
}

std::string tls_error_text(const char* what) {
	char buf[256] = "";
	const unsigned long code = ERR_get_error();
	if (code) ERR_error_string_n(code, buf, sizeof(buf));
	ERR_clear_error();
	return std::string("tls: ") + what + (code ? std::string(": ") + buf : std::string());
}

std::string tls_handshake_error(ssl_st* ssl) {
	const long verified = SSL_get_verify_result(ssl);
	if (verified == X509_V_OK) return tls_error_text("handshake failed");
	ERR_clear_error();
	return std::string("tls: certificate verification failed: ") + X509_verify_cert_error_string(verified);
}

}
