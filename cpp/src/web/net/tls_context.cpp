// Domain: web-source
#include "web/net/tls_context.hpp"

#include <memory>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "portus/tls_roots.hpp"
#include "portus/web/net/fetch_error.hpp"
#include "portus/web/net/ip_address.hpp"

namespace portus::web::net {

namespace {

using ContextPtr = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;

ContextPtr make_context() {
	ContextPtr context(SSL_CTX_new(TLS_client_method()), SSL_CTX_free);
	if (!context) throw FetchError("tls: cannot create the context");
	SSL_CTX_set_min_proto_version(context.get(), TLS1_2_VERSION);
	SSL_CTX_set_verify(context.get(), SSL_VERIFY_PEER, nullptr);
	const bool loaded = tls_trust_system_roots(context.get());
	ERR_clear_error();
	if (!loaded) throw FetchError("tls: cannot load the certificate authorities");
	return context;
}

}

ssl_ctx_st* client_tls_context() {
	static const ContextPtr context = make_context();
	return context.get();
}

bool expect_certificate_for(ssl_st* ssl, const std::string& host) {
	if (parse_ip_address(host)) return X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host.c_str()) == 1;
	return SSL_set_tlsext_host_name(ssl, host.c_str()) == 1 && X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), host.data(), host.size()) == 1;
}

}
