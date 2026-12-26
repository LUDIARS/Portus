// Domain: foundation-runtime
//手元に根の無い相手を、OS に聞いて確かめる。OS の役は、決めた根を答える関数が務める
#include "../src/core/tls_roots.hpp"

#include <memory>
#include <string>

#include <openssl/bio.h>
#include <openssl/pem.h>
#include <openssl/x509_vfy.h>

#include "portus/tls_roots.hpp"
#include "test.hpp"
#include "tls_certificate.hpp"

using portus::detail::RootFinder;
using portus::detail::X509Ptr;
using testing::make_authority;
using testing::make_issued;
using testing::Pem;

namespace {

struct Free {
	void operator()(BIO* bio) const { BIO_free(bio); }
	void operator()(SSL* ssl) const { SSL_free(ssl); }
	void operator()(SSL_CTX* context) const { SSL_CTX_free(context); }
	void operator()(EVP_PKEY* key) const { EVP_PKEY_free(key); }
};
using Context = std::unique_ptr<SSL_CTX, Free>;

X509Ptr read_certificate(const std::string& pem) {
	const std::unique_ptr<BIO, Free> bio(BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size())));
	return X509Ptr(PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr));
}

//OS の役。答える根 (空なら「知らない」) と、聞かれた回数
struct FakeOs {
	std::string root;
	int asked = 0;
	int sent = 0;
};
FakeOs fake_os;

X509Ptr ask_fake_os(X509*, const STACK_OF(X509)* sent) noexcept {
	++fake_os.asked;
	fake_os.sent = sk_X509_num(sent);
	return fake_os.root.empty() ? nullptr : read_certificate(fake_os.root);
}
constexpr RootFinder kFakeOs = ask_fake_os;

Context client_context() {
	Context context(SSL_CTX_new(TLS_client_method()));
	SSL_CTX_set_verify(context.get(), SSL_VERIFY_PEER, nullptr);
	return context;
}

Context client_asking_fake_os(const std::string& root) {
	fake_os = { .root = root };
	Context context = client_context();
	portus::detail::ask_for_missing_roots(context.get(), &kFakeOs);
	return context;
}

Context server_context(const Pem& own, const std::string& also_sent) {
	Context context(SSL_CTX_new(TLS_server_method()));
	SSL_CTX_use_certificate(context.get(), read_certificate(own.certificate).get());
	const std::unique_ptr<BIO, Free> bio(BIO_new_mem_buf(own.private_key.data(), static_cast<int>(own.private_key.size())));
	const std::unique_ptr<EVP_PKEY, Free> key(PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr));
	SSL_CTX_use_PrivateKey(context.get(), key.get());
	if (!also_sent.empty()) SSL_CTX_add1_chain_cert(context.get(), read_certificate(also_sent).get());
	return context;
}

//メモリの中で握手し、証明書の確かめの結果 (X509_V_OK など) を返す
long handshake(SSL_CTX* client_settings, const Pem& own, const std::string& also_sent = {}) {
	const Context server_settings = server_context(own, also_sent);
	const std::unique_ptr<SSL, Free> client(SSL_new(client_settings));
	const std::unique_ptr<SSL, Free> server(SSL_new(server_settings.get()));
	BIO* client_side = nullptr;
	BIO* server_side = nullptr;
	BIO_new_bio_pair(&client_side, 0, &server_side, 0);
	SSL_set_bio(client.get(), client_side, client_side);
	SSL_set_bio(server.get(), server_side, server_side);
	X509_VERIFY_PARAM_set1_host(SSL_get0_param(client.get()), "localhost", 0);
	SSL_set_connect_state(client.get());
	SSL_set_accept_state(server.get());
	int connected = 0;
	for (int turn = 0; turn < 10 && connected != 1; ++turn) {
		connected = SSL_do_handshake(client.get());
		SSL_do_handshake(server.get());
	}
	const long result = SSL_get_verify_result(client.get());
	CHECK_EQ(connected == 1, result == X509_V_OK);		//確かめに落ちたら、つながらない
	return result;
}

}

TEST(tls_roots_missing_root_is_asked, "手元に無い根は OS に聞き、答えは覚えない") {
	const Pem authority = make_authority("Portus test root");
	const Context client = client_asking_fake_os(authority.certificate);
	CHECK_EQ(handshake(client.get(), make_issued(authority)), static_cast<long>(X509_V_OK));
	CHECK_EQ(fake_os.asked, 1);

	//答えは覚えない。OS が信頼をやめたら、次からは通らない
	fake_os.root.clear();
	CHECK_EQ(handshake(client.get(), make_issued(authority)), static_cast<long>(X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY));
}

TEST(tls_roots_known_root_is_not_asked, "手元に根があれば OS に聞かない") {
	const Pem authority = make_authority("Portus test root");
	const Context client = client_asking_fake_os({});
	X509_STORE_add_cert(SSL_CTX_get_cert_store(client.get()), read_certificate(authority.certificate).get());
	CHECK_EQ(handshake(client.get(), make_issued(authority)), static_cast<long>(X509_V_OK));
	CHECK_EQ(fake_os.asked, 0);
}

TEST(tls_roots_name_and_dates_are_still_checked, "OS が根を信頼していても、名前と期限を確かめる") {
	const Pem authority = make_authority("Portus test root");
	const Context client = client_asking_fake_os(authority.certificate);
	CHECK_EQ(handshake(client.get(), make_issued(authority, "other.test")), static_cast<long>(X509_V_ERR_HOSTNAME_MISMATCH));
	CHECK_EQ(handshake(client.get(), make_issued(authority, "localhost", -7200, -3600)), static_cast<long>(X509_V_ERR_CERT_HAS_EXPIRED));
}

TEST(tls_roots_unrelated_root_does_not_help, "つながらない根を答えられても通さない") {
	const Pem authority = make_authority("Portus test root");
	//名前だけ同じ、別の鍵の根
	const Context client = client_asking_fake_os(make_authority("Portus test root").certificate);
	CHECK(handshake(client.get(), make_issued(authority)) != X509_V_OK);
	const Context other = client_asking_fake_os(make_authority("Another root").certificate);
	CHECK_EQ(handshake(other.get(), make_issued(authority)), static_cast<long>(X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY));
}

TEST(tls_roots_sent_root_is_not_trusted, "相手が根まで送ってきても、それだけでは信頼しない") {
	const Pem authority = make_authority("Portus test root");
	const Context client = client_asking_fake_os({});
	CHECK_EQ(handshake(client.get(), make_issued(authority), authority.certificate), static_cast<long>(X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN));
	CHECK_EQ(fake_os.asked, 1);
	CHECK(fake_os.sent >= 1);
}

TEST(tls_roots_os_refuses_unknown_authority, "本物の OS は、知らない認証局を断る (Windows では本当に Windows に聞く)") {
	const Pem authority = make_authority("Portus test root");
	const Context client = client_context();
	CHECK(portus::tls_trust_system_roots(client.get()));
	CHECK(handshake(client.get(), make_issued(authority)) != X509_V_OK);
	CHECK(handshake(client.get(), make_issued(authority), authority.certificate) != X509_V_OK);
	CHECK(handshake(client.get(), testing::make_self_signed()) != X509_V_OK);
}
