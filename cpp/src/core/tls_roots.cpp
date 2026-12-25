// Domain: foundation-runtime
#include "tls_roots.hpp"

#include <openssl/err.h>
#include <openssl/x509_vfy.h>

#include "portus/tls_roots.hpp"

namespace portus {

namespace {

struct StackDeleter {
	void operator()(STACK_OF(X509)* certificates) const { sk_X509_pop_free(certificates, X509_free); }
};
using StackPtr = std::unique_ptr<STACK_OF(X509), StackDeleter>;

bool reaches_known_root(X509_STORE_CTX* check, X509* leaf) {
	const StackPtr chain(X509_build_chain(leaf, X509_STORE_CTX_get0_untrusted(check), X509_STORE_CTX_get0_store(check), 1, nullptr, nullptr));
	ERR_clear_error();
	return chain != nullptr;
}

//OpenSSL の確かめの代わりに呼ばれる。根を 1 つ足すかどうかだけを決め、確かめるのは必ず X509_verify_cert
int verify_with_missing_root(X509_STORE_CTX* check, void* finder) {
	X509* const leaf = X509_STORE_CTX_get0_cert(check);
	if (!leaf || reaches_known_root(check, leaf)) return X509_verify_cert(check);
	const detail::X509Ptr root = (*static_cast<const detail::RootFinder*>(finder))(leaf, X509_STORE_CTX_get0_untrusted(check));
	if (!root) return X509_verify_cert(check);
	const StackPtr trusted(sk_X509_new_null());
	if (!trusted || X509_add_cert(trusted.get(), root.get(), X509_ADD_FLAG_UP_REF) != 1) return X509_verify_cert(check);
	X509_STORE_CTX_set0_trusted_stack(check, trusted.get());
	return X509_verify_cert(check);
}

}

namespace detail {

void ask_for_missing_roots(SSL_CTX* context, const RootFinder* finder) {
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): OpenSSL の C API が void* しか受けない。読むだけ (§C2.5)
	SSL_CTX_set_cert_verify_callback(context, verify_with_missing_root, const_cast<RootFinder*>(finder));
}

}

bool tls_trust_system_roots(ssl_ctx_st* context) {
	//Linux などは OS の CA ファイル / ディレクトリ (SSL_CERT_FILE / SSL_CERT_DIR で差し替え可)
	if (SSL_CTX_set_default_verify_paths(context) != 1) return false;
#if defined(_WIN32) && OPENSSL_VERSION_NUMBER >= 0x30200000L
	//Windows の既定パスはビルド時の OPENSSLDIR (たいてい存在しない) を指すだけで、OS の証明書ストアは見ない。
	//  OpenSSL 3.2 からの Windows ストア (ROOT) は、手元にある根をすぐ見つける。古い OpenSSL では毎回 OS に聞く
	if (SSL_CTX_load_verify_store(context, "org.openssl.winstore://") != 1) return false;
#endif
	if (detail::kOsRootFinder) detail::ask_for_missing_roots(context, &detail::kOsRootFinder);
	return true;
}

}
