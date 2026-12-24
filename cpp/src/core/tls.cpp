// Domain: foundation-runtime
#include "portus/tls.hpp"

#include <stdexcept>

#include <openssl/ssl.h>

#include "tls_client.hpp"
#include "tls_identity.hpp"

namespace portus {

std::shared_ptr<const TlsServerContext> TlsServerContext::from_pem(std::string_view certificate_chain_pem, std::string_view private_key_pem) {
	SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
	if (!ctx) throw std::invalid_argument(tls_error_text("cannot create context"));
	std::shared_ptr<const TlsServerContext> holder(new TlsServerContext(ctx));
	SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
	//再交渉はさせない (TLS 1.2 の再交渉で接続ごとの CPU を使わせない)
	SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION | SSL_OP_CIPHER_SERVER_PREFERENCE);
	SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
	tls_use_identity(*ctx, certificate_chain_pem, private_key_pem);
	return holder;
}

TlsServerContext::~TlsServerContext() {
	SSL_CTX_free(ctx_);
}

}
