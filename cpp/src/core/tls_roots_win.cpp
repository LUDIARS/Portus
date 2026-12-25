// Domain: foundation-runtime
//Windows に、証明書がたどり着く根を聞く。手元に無い公開の根は、ここで Windows が取り寄せる (POSIX は tls_roots_posix.cpp)
#include <windows.h>
//windows.h の後に置く
#include <wincrypt.h>

#include "tls_roots.hpp"

namespace portus::detail {

namespace {

struct OpenSslDeleter {
	void operator()(unsigned char* bytes) const { OPENSSL_free(bytes); }
};
struct StoreDeleter {
	void operator()(void* store) const { CertCloseStore(store, 0); }
};
struct CertificateDeleter {
	void operator()(const CERT_CONTEXT* certificate) const { CertFreeCertificateContext(certificate); }
};
struct ChainDeleter {
	void operator()(const CERT_CHAIN_CONTEXT* chain) const { CertFreeCertificateChain(chain); }
};

struct Der {
	std::unique_ptr<unsigned char, OpenSslDeleter> bytes;
	DWORD size = 0;
};

Der der_of(X509* certificate) {
	unsigned char* bytes = nullptr;
	const int size = i2d_X509(certificate, &bytes);
	if (size <= 0) return {};
	return { std::unique_ptr<unsigned char, OpenSslDeleter>(bytes), static_cast<DWORD>(size) };
}

using StorePtr = std::unique_ptr<void, StoreDeleter>;
using CertificatePtr = std::unique_ptr<const CERT_CONTEXT, CertificateDeleter>;
using ChainPtr = std::unique_ptr<const CERT_CHAIN_CONTEXT, ChainDeleter>;

StorePtr store_of(const STACK_OF(X509)* certificates) {
	StorePtr store(CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr));
	for (int index = 0; store && index < sk_X509_num(certificates); ++index) {
		if (const Der der = der_of(sk_X509_value(certificates, index)); der.bytes) CertAddEncodedCertificateToStore(store.get(), X509_ASN_ENCODING, der.bytes.get(), der.size, CERT_STORE_ADD_ALWAYS, nullptr);
	}
	return store;
}

ChainPtr chain_of(const CERT_CONTEXT* leaf, void* sent) {
	char server_auth[] = szOID_PKIX_KP_SERVER_AUTH;
	LPSTR usages[] = { server_auth };
	CERT_CHAIN_PARA wanted{};
	wanted.cbSize = sizeof wanted;
	wanted.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
	wanted.RequestedUsage.Usage.cUsageIdentifier = 1;
	wanted.RequestedUsage.Usage.rgpszUsageIdentifier = usages;
	const CERT_CHAIN_CONTEXT* chain = nullptr;
	//証明書に書かれた番地 (AIA) へは取りに行かせない。書いたのは相手なので、内側の番地へ要求を出させられてしまう
	if (!CertGetCertificateChain(nullptr, leaf, nullptr, sent, &wanted, CERT_CHAIN_DISABLE_AIA, nullptr, &chain)) return nullptr;
	return ChainPtr(chain);
}

//期限・用途・取り消された根など、Windows が 1 つでも難を付けたら信頼しない
bool is_trusted(const CERT_CHAIN_CONTEXT& chain) {
	if (chain.TrustStatus.dwErrorStatus != CERT_TRUST_NO_ERROR || chain.cChain == 0) return false;
	CERT_CHAIN_POLICY_PARA policy{};
	policy.cbSize = sizeof policy;
	CERT_CHAIN_POLICY_STATUS status{};
	status.cbSize = sizeof status;
	return CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_BASE, &chain, &policy, &status) && status.dwError == 0;
}

X509Ptr find_windows_root(X509* leaf, const STACK_OF(X509)* sent) noexcept {
	const Der der = der_of(leaf);
	if (!der.bytes) return nullptr;
	const CertificatePtr certificate(CertCreateCertificateContext(X509_ASN_ENCODING, der.bytes.get(), der.size));
	const StorePtr store = store_of(sent);
	if (!certificate || !store) return nullptr;
	const ChainPtr chain = chain_of(certificate.get(), store.get());
	if (!chain || !is_trusted(*chain)) return nullptr;
	const CERT_SIMPLE_CHAIN& last = *chain->rgpChain[chain->cChain - 1];
	if (last.cElement == 0) return nullptr;
	const CERT_CONTEXT& root = *last.rgpElement[last.cElement - 1]->pCertContext;
	const unsigned char* bytes = root.pbCertEncoded;
	return X509Ptr(d2i_X509(nullptr, &bytes, static_cast<long>(root.cbCertEncoded)));
}

}

const RootFinder kOsRootFinder = find_windows_root;

}
