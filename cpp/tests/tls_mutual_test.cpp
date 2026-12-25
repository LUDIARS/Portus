// Domain: foundation-runtime
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include <openssl/pem.h>
#include <openssl/ssl.h>

#include "portus/socket.hpp"
#include "portus/tcp_conn.hpp"
#include "portus/tls_mutual.hpp"
#include "test.hpp"
#include "tls_certificate.hpp"

using namespace portus;
using testing::make_self_signed;
using testing::Pem;

namespace {

constexpr const char* kAlpn = "test-service/2";
constexpr std::size_t kMaxBuffered = 16 * 1024 * 1024;

//登録した公開鍵の持ち主だけを、名前を付けて通す
TlsPeerVerifier allow(const Pem& pem, const std::string& name) {
	return [key = tls_key_sha256(pem.certificate).value(), name](const TlsPeerView& peer) -> std::optional<std::string> {
		if (peer.key_sha256 != key) return std::nullopt;
		return name;
	};
}

TlsMutualConfig config(const Pem& own, TlsPeerVerifier verify, const char* alpn = kAlpn) {
	return TlsMutualConfig{ .certificate_chain_pem = own.certificate, .private_key_pem = own.private_key, .alpn = alpn, .verify_peer = std::move(verify) };
}

std::shared_ptr<const TlsMutualContext> context(TlsRole role, TlsMutualConfig settings) {
	auto made = TlsMutualContext::create(role, std::move(settings));
	if (!made.context) throw std::runtime_error(made.problem);
	return made.context;
}

//片側の記録。ループスレッドが書き、テストが読む
struct Side {
	std::mutex mu;
	std::shared_ptr<TcpConn> conn;
	TlsPeer peer;
	std::string received;
	std::string failure;
	bool secure = false;
	bool data_before_secure = false;
	bool closed = false;

	void attach(const std::shared_ptr<TcpConn>& made, bool echo) {
		conn = made;
		TcpConn* raw = made.get();
		made->set_on_secure([this, raw] {
			std::lock_guard<std::mutex> lock(mu);
			secure = true;
			peer = raw->tls_peer();
		});
		made->set_on_data([this, raw, echo](const char* data, std::size_t size) {
			{
				std::lock_guard<std::mutex> lock(mu);
				if (!secure) data_before_secure = true;
				received.append(data, size);
			}
			if (echo) raw->write(std::string(data, size));
		});
		made->set_on_close([this, raw] {
			std::lock_guard<std::mutex> lock(mu);
			failure = raw->tls_failure();
			closed = true;
		});
	}
	bool check(const std::function<bool(const Side&)>& test) {
		std::lock_guard<std::mutex> lock(mu);
		return test(*this);
	}
};

//ループバックの 1 本の接続の両端。server は届いたものを送り返す
struct Pair {
	LoopThread lt;
	Side server;
	Side client;
	Listener listener = listen_tcp("127.0.0.1", 0);

	explicit Pair(const std::shared_ptr<const TlsMutualContext>& server_context) {
		lt.loop().dispatch_sync([&] {
			lt.loop().add(listener.fd, kRead, [this, server_context](unsigned) {
				const socket_t fd = accept_tcp(listener.fd, nullptr);
				if (fd == kInvalidSocket) return;
				auto made = std::make_shared<TcpConn>(lt.loop(), fd, kMaxBuffered);
				made->enable_tls_mutual(server_context);
				server.attach(made, true);
				made->start();
			});
		});
	}
	~Pair() {
		lt.loop().dispatch_sync([&] {
			lt.loop().remove(listener.fd);
			close_socket(listener.fd);
			for (Side* side : { &server, &client }) {
				if (side->conn) side->conn->close();
				side->conn.reset();
			}
		});
	}
	void connect(const std::shared_ptr<const TlsMutualContext>& client_context, const std::string& first) {
		const socket_t fd = connect_tcp("127.0.0.1", listener.port, 5000);
		lt.loop().dispatch_sync([&] {
			auto made = std::make_shared<TcpConn>(lt.loop(), fd, kMaxBuffered);
			made->enable_tls_mutual(client_context);
			client.attach(made, false);
			made->start();
			made->write(first);
		});
	}
};

//つないで、両端とも閉じ、server に中身が一つも届かないこと
void check_refused(const std::shared_ptr<const TlsMutualContext>& server, const std::shared_ptr<const TlsMutualContext>& client) {
	Pair pair(server);
	pair.connect(client, "secret");
	CHECK(testing::wait_until([&] { return pair.client.check([](const Side& s) { return s.closed; }); }));
	CHECK(testing::wait_until([&] { return pair.server.check([](const Side& s) { return s.closed; }); }));
	CHECK(pair.server.check([](const Side& s) { return s.received.empty() && !s.secure && s.failure.find("tls: ") == 0; }));
	CHECK(pair.client.check([](const Side& s) { return s.received.empty(); }));
}

//相互認証の決まりを守らない client。OpenSSL を直接使う
struct RawClient {
	SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
	SSL* ssl = nullptr;
	socket_t fd = kInvalidSocket;

	void connect(int port) {
		fd = connect_tcp("127.0.0.1", port, 5000);
		SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);	//ここでは server 側の拒否だけを見る
		ssl = SSL_new(ctx);
		SSL_set_fd(ssl, static_cast<int>(fd));
		SSL_set_connect_state(ssl);
	}
	//server が閉じるまで進める。受け取った平文を返す
	std::string run() {
		std::string got;
		char buf[256];
		for (int i = 0; i < 100; ++i) {
			const int n = SSL_read(ssl, buf, sizeof(buf));
			if (n > 0) {
				got.append(buf, static_cast<std::size_t>(n));
				continue;
			}
			const int error = SSL_get_error(ssl, n);
			if (error != SSL_ERROR_WANT_READ || wait_socket(fd, kRead, 3000) == 0) break;
		}
		return got;
	}
	~RawClient() {
		SSL_free(ssl);
		SSL_CTX_free(ctx);
		if (fd != kInvalidSocket) close_socket(fd);
	}
};

}

TEST(tls_mutual_round_trip, "相互認証の TLS: 両端が相手の名前を知り、レコードをまたぐ大きさでも往復する") {
	const Pem a = make_self_signed("a");
	const Pem b = make_self_signed("b");
	Pair pair(context(TlsRole::server, config(a, allow(b, "client-b"))));
	//ハンドシェイクの前に書いた分も、相手を確かめてから送る
	const std::string first(300 * 1024 + 7, 'x');
	pair.connect(context(TlsRole::client, config(b, allow(a, "server-a"))), first);
	CHECK(testing::wait_until([&] { return pair.client.check([&](const Side& s) { return s.received == first; }); }, 10000));
	CHECK(pair.client.check([&](const Side& s) { return s.secure && s.peer.name == "server-a" && s.peer.key_sha256 == tls_key_sha256(a.certificate) && !s.data_before_secure && !s.closed; }));
	CHECK(pair.server.check([&](const Side& s) { return s.secure && s.peer.name == "client-b" && s.peer.key_sha256 == tls_key_sha256(b.certificate) && !s.data_before_secure && !s.closed; }));
}

TEST(tls_mutual_refuses_unknown_peer, "相互認証の TLS: 登録していない鍵・期限切れ・有効期間の前・ALPN の違いは、どちら側でも断る") {
	const Pem a = make_self_signed("a");
	const Pem b = make_self_signed("b");
	const Pem stranger = make_self_signed("b");	//名前が同じでも鍵が違う
	const auto server = context(TlsRole::server, config(a, allow(b, "b")));
	const auto client = context(TlsRole::client, config(b, allow(a, "a")));
	check_refused(server, context(TlsRole::client, config(stranger, allow(a, "a"))));
	check_refused(context(TlsRole::server, config(stranger, allow(b, "b"))), client);
	check_refused(context(TlsRole::server, config(a, allow(b, "b"), "test-service/1")), client);

	const Pem expired = make_self_signed("b", -7200, -3600);
	const Pem future = make_self_signed("b", 3600, 7200);
	for (const Pem& bad : { expired, future }) {
		check_refused(context(TlsRole::server, config(a, allow(bad, "b"))), context(TlsRole::client, config(bad, allow(a, "a"))));
		check_refused(context(TlsRole::server, config(bad, allow(b, "b"))), context(TlsRole::client, config(b, allow(bad, "a"))));
	}
}

TEST(tls_mutual_verifier_failure, "相互認証の TLS: 確かめる関数の例外と、空の名前は拒否になる") {
	const Pem a = make_self_signed("a");
	const Pem b = make_self_signed("b");
	const auto client = context(TlsRole::client, config(b, allow(a, "a")));
	check_refused(context(TlsRole::server, config(a, [](const TlsPeerView&) -> std::optional<std::string> { throw std::runtime_error("down"); })), client);
	check_refused(context(TlsRole::server, config(a, [](const TlsPeerView&) -> std::optional<std::string> { return ""; })), client);
}

TEST(tls_mutual_client_learns_refusal, "相互認証の TLS: 自分の証明書を断られた client は、つながった後に理由つきで閉じる") {
	const Pem a = make_self_signed("a");
	const Pem b = make_self_signed("b");
	Pair pair(context(TlsRole::server, config(a, [](const TlsPeerView&) { return std::optional<std::string>(); })));
	pair.connect(context(TlsRole::client, config(b, allow(a, "a"))), "");
	CHECK(testing::wait_until([&] { return pair.client.check([](const Side& s) { return s.closed; }); }));
	CHECK(pair.client.check([](const Side& s) { return s.secure && s.failure.find("tls: connection failed") == 0; }));
}

TEST(tls_mutual_raw_clients, "相互認証の TLS: 証明書を示さない・TLS 1.2・ALPN を示さない相手を断る") {
	const Pem a = make_self_signed("a");
	std::atomic<int> asked{ 0 };
	const auto server = context(TlsRole::server, config(a, [&](const TlsPeerView&) {
		++asked;
		return std::optional<std::string>("anyone");
	}));
	const std::string alpn = std::string(1, static_cast<char>(std::string(kAlpn).size())) + kAlpn;
	const std::vector<unsigned char> protos(alpn.begin(), alpn.end());
	const auto offer = [&](RawClient& client) { return SSL_CTX_set_alpn_protos(client.ctx, protos.data(), static_cast<unsigned int>(protos.size())) == 0; };
	const auto refused = [&](RawClient& client) {
		Pair pair(server);
		client.connect(pair.listener.port);
		CHECK_EQ(client.run(), "");
		CHECK(testing::wait_until([&] { return pair.server.check([](const Side& s) { return s.closed; }); }));
		CHECK(pair.server.check([](const Side& s) { return !s.secure; }));
	};
	RawClient no_certificate;
	CHECK(offer(no_certificate));
	refused(no_certificate);

	RawClient old;
	CHECK(offer(old));
	SSL_CTX_set_max_proto_version(old.ctx, TLS1_2_VERSION);
	refused(old);

	const Pem b = make_self_signed("b");
	RawClient no_alpn;
	BIO* certificate = BIO_new_mem_buf(b.certificate.data(), static_cast<int>(b.certificate.size()));
	BIO* key = BIO_new_mem_buf(b.private_key.data(), static_cast<int>(b.private_key.size()));
	X509* leaf = PEM_read_bio_X509(certificate, nullptr, nullptr, nullptr);
	EVP_PKEY* private_key = PEM_read_bio_PrivateKey(key, nullptr, nullptr, nullptr);
	CHECK_EQ(SSL_CTX_use_certificate(no_alpn.ctx, leaf), 1);
	CHECK_EQ(SSL_CTX_use_PrivateKey(no_alpn.ctx, private_key), 1);
	X509_free(leaf);
	EVP_PKEY_free(private_key);
	BIO_free(certificate);
	BIO_free(key);
	refused(no_alpn);
	CHECK_EQ(asked.load(), 0);
}

TEST(tls_mutual_context_errors, "相互認証の TLS: 使えない設定は理由つきで断り、指紋は証明書から読める") {
	const Pem a = make_self_signed("a");
	const Pem b = make_self_signed("b");
	const auto problem = [](TlsMutualConfig settings) { return TlsMutualContext::create(TlsRole::server, std::move(settings)).problem; };
	CHECK_EQ(problem(config(a, allow(b, "b"))), "");
	CHECK_EQ(problem(config(a, nullptr)), "tls: verify_peer is required");
	CHECK_EQ(problem(config(a, allow(b, "b"), "")), "tls: alpn must be 1 to 255 bytes");
	CHECK_EQ(problem(config(a, allow(b, "b"), std::string(256, 'a').c_str())), "tls: alpn must be 1 to 255 bytes");
	CHECK(problem(config(Pem{ a.certificate, b.private_key }, allow(b, "b"))).find("tls: ") == 0);
	CHECK_EQ(problem(config(Pem{ "", a.private_key }, allow(b, "b"))), "tls: certificate chain is empty or too large");

	CHECK_EQ(tls_key_sha256(a.certificate).value_or("").size(), 64u);
	CHECK(tls_key_sha256(a.certificate) != tls_key_sha256(b.certificate));
	CHECK(!tls_key_sha256("not a pem"));
}
