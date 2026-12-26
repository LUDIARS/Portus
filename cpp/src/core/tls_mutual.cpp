// Domain: foundation-runtime
#include "portus/tls_mutual.hpp"

#include <ctime>
#include <stdexcept>
#include <utility>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>

#include "portus/crypto.hpp"
#include "portus/tcp_conn.hpp"
#include "portus/util.hpp"
#include "tls_client.hpp"
#include "tls_identity.hpp"

namespace portus {

namespace {

constexpr std::size_t kMaxAlpnBytes = 255;
constexpr long kMaxPeerCertificateBytes = 32 * 1024;	//相手が示す証明書の合計。認証の前に受け取る量を抑える

std::string to_bytes(int size, unsigned char* raw) {
	const OpensslPtr<unsigned char> owned(raw);
	return size > 0 ? std::string(raw, raw + size) : std::string();
}

std::string key_fingerprint(const X509& certificate) {
	unsigned char* raw = nullptr;
	const int size = i2d_X509_PUBKEY(X509_get_X509_PUBKEY(&certificate), &raw);
	const std::string der = to_bytes(size, raw);
	return der.empty() ? std::string() : hex(sha256(der));
}

int validity_error(const X509& certificate) {
	const std::time_t now = std::time(nullptr);
	//比べられない (-2) ときも、有効とは扱わない
	const int start = ASN1_TIME_cmp_time_t(X509_get0_notBefore(&certificate), now);
	if (start != -1 && start != 0) return X509_V_ERR_CERT_NOT_YET_VALID;
	if (ASN1_TIME_cmp_time_t(X509_get0_notAfter(&certificate), now) != 1) return X509_V_ERR_CERT_HAS_EXPIRED;
	return X509_V_OK;
}

}

struct TlsMutualContext::Callbacks {
	//相手を受け入れるなら X509_V_OK。相手は SSL の持ち主 (TcpConn) が渡した場所へ入れる
	static int judge(const TlsMutualContext& self, const X509_STORE_CTX& store) {
		const auto* ssl = static_cast<const SSL*>(X509_STORE_CTX_get_ex_data(&store, SSL_get_ex_data_X509_STORE_CTX_idx()));
		const X509* certificate = X509_STORE_CTX_get0_cert(&store);
		auto* accepted = ssl ? static_cast<TlsPeer*>(SSL_get_app_data(ssl)) : nullptr;
		if (!certificate || !accepted) return X509_V_ERR_APPLICATION_VERIFICATION;
		//ALPN を示さない相手には選択のコールバックが呼ばれないので、ここで一致を確かめる
		const unsigned char* selected = nullptr;
		unsigned int size = 0;
		SSL_get0_alpn_selected(ssl, &selected, &size);
		if (!selected || std::string(selected, selected + size) != self.alpn_.substr(1)) return X509_V_ERR_APPLICATION_VERIFICATION;
		if (const int error = validity_error(*certificate)) return error;

		unsigned char* raw = nullptr;
		const int der_size = i2d_X509(certificate, &raw);
		const std::string der = to_bytes(der_size, raw);
		std::string key = key_fingerprint(*certificate);
		if (der.empty() || key.empty()) return X509_V_ERR_APPLICATION_VERIFICATION;
		std::optional<std::string> name = self.verify_peer_(TlsPeerView{ key, der });
		if (!name || name->empty()) return X509_V_ERR_APPLICATION_VERIFICATION;
		*accepted = TlsPeer{ std::move(*name), std::move(key) };
		return X509_V_OK;
	}

	//OpenSSL の証明書の検証を置き換える。1 なら受け入れる
	static int verify(X509_STORE_CTX* store, void* arg) noexcept {
		int result = X509_V_ERR_APPLICATION_VERIFICATION;
		try {
			result = judge(*static_cast<const TlsMutualContext*>(arg), *store);
		} catch (...) {
			result = X509_V_ERR_APPLICATION_VERIFICATION;	//確かめられない相手は受け入れない
		}
		ERR_clear_error();
		X509_STORE_CTX_set_error(store, result);
		return result == X509_V_OK ? 1 : 0;
	}

	static int select_alpn(SSL*, const unsigned char** out, unsigned char* out_size, const unsigned char* offered, unsigned int offered_size, void* arg) noexcept {
		const std::string& wanted = static_cast<const TlsMutualContext*>(arg)->alpn_;
		unsigned char* chosen = nullptr;
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
		const auto* mine = reinterpret_cast<const unsigned char*>(wanted.data());
		if (SSL_select_next_proto(&chosen, out_size, mine, static_cast<unsigned int>(wanted.size()), offered, offered_size) != OPENSSL_NPN_NEGOTIATED) return SSL_TLSEXT_ERR_ALERT_FATAL;
		*out = chosen;
		return SSL_TLSEXT_ERR_OK;
	}
};

TlsMutualContext::TlsMutualContext(TlsRole role, std::string alpn, TlsPeerVerifier verify_peer)
	: role_(role)
	, alpn_(static_cast<char>(static_cast<unsigned char>(alpn.size())) + alpn)
	, verify_peer_(std::move(verify_peer))
	, ctx_(SSL_CTX_new(role == TlsRole::server ? TLS_server_method() : TLS_client_method())) {}

TlsMutualContext::~TlsMutualContext() {
	SSL_CTX_free(ctx_);
}

void TlsMutualContext::configure() {
	if (!ctx_) throw std::invalid_argument(tls_error_text("cannot create context"));
	SSL_CTX_set_session_cache_mode(ctx_, SSL_SESS_CACHE_OFF);
	SSL_CTX_set_options(ctx_, SSL_OP_NO_TICKET);
	SSL_CTX_set_max_cert_list(ctx_, kMaxPeerCertificateBytes);
	SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
	SSL_CTX_set_cert_verify_callback(ctx_, &Callbacks::verify, this);
	bool ok = SSL_CTX_set_min_proto_version(ctx_, TLS1_3_VERSION) == 1 && SSL_CTX_set_max_proto_version(ctx_, TLS1_3_VERSION) == 1;
	ok = ok && SSL_CTX_set_num_tickets(ctx_, 0) == 1 && SSL_CTX_set_max_early_data(ctx_, 0) == 1 && SSL_CTX_set_recv_max_early_data(ctx_, 0) == 1;
	if (role_ == TlsRole::server) {
		SSL_CTX_set_alpn_select_cb(ctx_, &Callbacks::select_alpn, this);
	} else {
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
		const auto* offered = reinterpret_cast<const unsigned char*>(alpn_.data());
		ok = ok && SSL_CTX_set_alpn_protos(ctx_, offered, static_cast<unsigned int>(alpn_.size())) == 0;	//この関数だけ 0 が成功
	}
	if (!ok) throw std::invalid_argument(tls_error_text("cannot configure context"));
}

TlsMutualContext::Created TlsMutualContext::create(TlsRole role, TlsMutualConfig config) {
	if (config.alpn.empty() || config.alpn.size() > kMaxAlpnBytes) return { nullptr, "tls: alpn must be 1 to 255 bytes" };
	if (!config.verify_peer) return { nullptr, "tls: verify_peer is required" };
	try {
		const std::shared_ptr<TlsMutualContext> made(new TlsMutualContext(role, std::move(config.alpn), std::move(config.verify_peer)));
		made->configure();
		tls_use_identity(*made->ctx_, config.certificate_chain_pem, config.private_key_pem);
		return { made, {} };
	} catch (const std::invalid_argument& error) {
		return { nullptr, error.what() };
	}
}

std::optional<std::string> tls_key_sha256(std::string_view certificate_pem) {
	try {
		std::string key = key_fingerprint(*tls_read_leaf(*tls_pem_bio(certificate_pem, "certificate")));
		if (key.empty()) return std::nullopt;
		return key;
	} catch (const std::invalid_argument&) {
		return std::nullopt;
	}
}

}
