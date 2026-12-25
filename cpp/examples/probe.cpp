#include <cstdio>
#include <string>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include "portus/net.hpp"
//以前の作り (手元のストアだけ)
static std::string old_way(const std::string& host) {
	SSL_CTX* c = SSL_CTX_new(TLS_client_method());
	SSL_CTX_set_verify(c, SSL_VERIFY_PEER, nullptr);
	SSL_CTX_set_default_verify_paths(c);
#if OPENSSL_VERSION_NUMBER >= 0x30200000L
	SSL_CTX_load_verify_store(c, "org.openssl.winstore://");
#endif
	BIO* b = BIO_new_ssl_connect(c); SSL* s = nullptr; BIO_get_ssl(b, &s);
	BIO_set_conn_hostname(b, (host + ":443").c_str());
	SSL_set_tlsext_host_name(s, host.c_str()); SSL_set1_host(s, host.c_str());
	const long ok = BIO_do_connect(b);
	std::string r = ok == 1 ? "OK" : std::string("NG ") + X509_verify_cert_error_string(SSL_get_verify_result(s));
	BIO_free_all(b); SSL_CTX_free(c); ERR_clear_error(); return r;
}
int main(int n, char** v) {
	std::printf("%s\n", OpenSSL_version(OPENSSL_VERSION));
	for (int i = 1; i < n; ++i) {
		const std::string before = old_way(v[i]);
		std::string now;
		try { now = "OK " + std::to_string(portus::fetch(std::string("https://") + v[i] + "/").status); } catch (const std::exception& e) { now = std::string("NG ") + e.what(); }
		std::printf("%-32s old: %-50s | new: %s\n", v[i], before.c_str(), now.c_str());
	}
}
