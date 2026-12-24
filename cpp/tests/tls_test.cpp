// Domain: foundation-runtime
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "portus/http.hpp"
#include "portus/http_websocket.hpp"
#include "portus/id.hpp"
#include "portus/net.hpp"
#include "portus/socket.hpp"
#include "portus/tls.hpp"
#include "test.hpp"

using namespace portus;

namespace {

struct Pem {
	std::string certificate;
	std::string private_key;
};

std::string bio_text(BIO* bio) {
	char* data = nullptr;
	const long size = BIO_get_mem_data(bio, &data);
	std::string out(data, static_cast<std::size_t>(size > 0 ? size : 0));
	BIO_free(bio);
	return out;
}

//テスト専用の自己署名証明書 (localhost、P-256)。毎回作る使い捨て
Pem make_self_signed(const char* host = "localhost") {
	EVP_PKEY* key = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
	X509* cert = X509_new();
	X509_set_version(cert, 2);
	ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
	X509_gmtime_adj(X509_getm_notBefore(cert), -60);
	X509_gmtime_adj(X509_getm_notAfter(cert), 3600);
	X509_set_pubkey(cert, key);
	X509_NAME* name = X509_get_subject_name(cert);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
	X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(host), -1, -1, 0);
	X509_set_issuer_name(cert, name);
	X509V3_CTX v3;
	X509V3_set_ctx_nodb(&v3);
	X509V3_set_ctx(&v3, cert, cert, nullptr, nullptr, 0);
	const std::string san = std::string("DNS:") + host;
	X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &v3, NID_subject_alt_name, san.c_str());
	X509_add_ext(cert, ext, -1);
	X509_EXTENSION_free(ext);
	X509_sign(cert, key, EVP_sha256());

	BIO* cert_bio = BIO_new(BIO_s_mem());
	PEM_write_bio_X509(cert_bio, cert);
	BIO* key_bio = BIO_new(BIO_s_mem());
	PEM_write_bio_PrivateKey(key_bio, key, nullptr, nullptr, 0, nullptr, nullptr);
	X509_free(cert);
	EVP_PKEY_free(key);
	return Pem{ bio_text(cert_bio), bio_text(key_bio) };
}

//fetch の ca_file に渡す一時ファイル
struct CaFile {
	std::filesystem::path path;
	explicit CaFile(const std::string& pem) : path(std::filesystem::temp_directory_path() / ("portus-tls-" + uuidv4() + ".pem")) {
		std::ofstream(path, std::ios::binary) << pem;
	}
	~CaFile() {
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}
};

struct TlsFixture {
	LoopThread lt;
	Pem pem = make_self_signed();
	CaFile ca{ pem.certificate };
	std::unique_ptr<HttpServer> server;
	int port = 0;

	explicit TlsFixture(HttpServerOptions options) {
		options.tls = TlsServerContext::from_pem(pem.certificate, pem.private_key);
		server.reset(new HttpServer(lt.loop(), std::move(options)));
		port = server->listen(0);
	}
	~TlsFixture() { server->close(); }

	std::string url(const std::string& path) const { return "https://localhost:" + std::to_string(port) + path; }

	FetchResponse request(const std::string& method, const std::string& path, const std::string& body = "") const {
		FetchRequest req;
		req.method = method;
		req.body = body;
		req.timeout_ms = 10000;
		req.ca_file = ca.path.string();
		return fetch(url(path), req);
	}
};

//TLS の生の接続 (パイプライン・途中で黙る相手を試す)。読みは期限つき
struct RawTlsClient {
	SSL_CTX* ctx = nullptr;
	SSL* ssl = nullptr;
	socket_t fd = kInvalidSocket;

	explicit RawTlsClient(int port, bool handshake = true) {
		fd = connect_tcp("127.0.0.1", port, 5000);
		if (!handshake) return;
		ctx = SSL_CTX_new(TLS_client_method());
		SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);	//ここではサーバ側の入出力だけを見る
		ssl = SSL_new(ctx);
		SSL_set_fd(ssl, static_cast<int>(fd));
		//connect_tcp のソケットは非ブロッキング。待ちを挟んで進める
		retry([&] { return SSL_connect(ssl); }, "handshake failed");
	}

	template <typename Op>
	int retry(Op op, const char* what) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		for (;;) {
			const int r = op();
			if (r > 0) return r;
			const int err = SSL_get_error(ssl, r);
			const unsigned interest = err == SSL_ERROR_WANT_READ ? kRead : err == SSL_ERROR_WANT_WRITE ? kWrite : 0u;
			const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
			if (interest == 0 || left <= 0 || wait_socket(fd, interest, static_cast<int>(left)) == 0) throw std::runtime_error(what);
		}
	}
	~RawTlsClient() {
		if (ssl) SSL_free(ssl);
		if (ctx) SSL_CTX_free(ctx);
		if (fd != kInvalidSocket) close_socket(fd);
	}

	//parts を 1 つずつ別の TLS レコードにし、まとめて 1 回でソケットへ書く (サーバは 1 回の受信で複数レコードを受ける)
	void send_records(const std::vector<std::string>& parts) {
		BIO* mem = BIO_new(BIO_s_mem());
		SSL_set0_wbio(ssl, mem);	//以前の wbio (ソケット) は解放される
		for (const auto& part : parts) {
			if (SSL_write(ssl, part.data(), static_cast<int>(part.size())) != static_cast<int>(part.size())) throw std::runtime_error("write failed");
		}
		char* data = nullptr;
		const long size = BIO_get_mem_data(mem, &data);
		const std::string wire(data, static_cast<std::size_t>(size));
		SSL_set0_wbio(ssl, BIO_new_socket(static_cast<int>(fd), BIO_NOCLOSE));
		std::size_t done = 0;
		while (done < wire.size()) {
			const long n = socket_send(fd, wire.data() + done, wire.size() - done);
			if (n > 0) {
				done += static_cast<std::size_t>(n);
			} else if (!last_error_would_block() || wait_socket(fd, kWrite, 5000) == 0) {
				throw std::runtime_error("send failed");
			}
		}
	}

	void send(const std::string& data) {
		std::size_t done = 0;
		while (done < data.size()) {
			done += static_cast<std::size_t>(retry([&] { return SSL_write(ssl, data.data() + done, static_cast<int>(data.size() - done)); }, "write failed"));
		}
	}

	//needle が count 回現れるまで読む。期限切れ・切断なら、それまでに読めた分を返す
	std::string read_until(const std::string& needle, int count, int timeout_ms = 5000) {
		std::string got;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
		auto occurrences = [&] {
			int n = 0;
			for (std::size_t pos = got.find(needle); pos != std::string::npos; pos = got.find(needle, pos + 1)) ++n;
			return n;
		};
		while (occurrences() < count) {
			if (SSL_pending(ssl) == 0) {
				const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
				if (left <= 0 || wait_socket(fd, kRead, static_cast<int>(left)) == 0) break;
			}
			char buf[4096];
			const int n = SSL_read(ssl, buf, sizeof(buf));
			if (n <= 0) {
				if (SSL_get_error(ssl, n) == SSL_ERROR_WANT_READ) continue;
				break;
			}
			got.append(buf, static_cast<std::size_t>(n));
		}
		return got;
	}
};

}

TEST(tls_basics, "TLS: HTTPS で GET / POST・大きな応答と要求ボディ・証明書の検証") {
	HttpServerOptions options;
	options.max_body_bytes = 1024 * 1024;
	options.routes = {
		{ "GET", "/hello", [](RequestContext& ctx) -> Reply { return "hello " + ctx.remote_addr.substr(0, 9); } },
		{ "POST", "/size", [](RequestContext& ctx) -> Reply { return std::to_string(ctx.body.size()); } },
		{ "GET", "/big", [](RequestContext&) -> Reply { return std::string(300 * 1024, 'x'); } },
	};
	TlsFixture f(std::move(options));

	const FetchResponse r1 = f.request("GET", "/hello");
	CHECK_EQ(r1.status, 200);
	CHECK_EQ(r1.body, "hello 127.0.0.1");

	//TLS レコード (16 KB) と 1 回の受信 (64 KB) をまたぐ要求ボディ
	const FetchResponse r2 = f.request("POST", "/size", std::string(200 * 1024 + 7, 'b'));
	CHECK_EQ(r2.status, 200);
	CHECK_EQ(r2.body, std::to_string(200 * 1024 + 7));

	const FetchResponse r3 = f.request("GET", "/big");
	CHECK_EQ(r3.status, 200);
	CHECK_EQ(r3.body.size(), 300u * 1024u);

	//信頼していない証明書は検証で失敗する (本当に TLS で応えている)
	FetchRequest untrusted;
	untrusted.timeout_ms = 5000;
	CHECK_THROWS(fetch(f.url("/hello"), untrusted));
	//平文の要求には応えない
	FetchRequest plain;
	plain.timeout_ms = 3000;
	CHECK_THROWS(fetch("http://127.0.0.1:" + std::to_string(f.port) + "/hello", plain));
}

TEST(tls_pipeline, "TLS: 1 回で届いた複数の要求を、ハンドラの処理中も取りこぼさず順に返す") {
	HttpServerOptions options;
	options.routes = {
		{ "GET", "/n/{id}", [](RequestContext& ctx) -> Reply {
			std::this_thread::sleep_for(std::chrono::milliseconds(20));	//ワーカーで処理中に、残りの要求が OpenSSL 内に残る
			return "body-" + ctx.params.at("id").as_string() + ";";
		} },
	};
	TlsFixture f(std::move(options));

	RawTlsClient client(f.port);
	std::vector<std::string> requests;
	for (int i = 0; i < 5; ++i) requests.push_back("GET /n/" + std::to_string(i) + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
	client.send_records(requests);
	const std::string got = client.read_until("body-", 5);
	for (int i = 0; i < 5; ++i) CHECK(got.find("body-" + std::to_string(i) + ";") != std::string::npos);
	CHECK(got.find("body-0;") < got.find("body-4;"));
}

TEST(tls_keep_alive, "TLS: keep-alive で同じ接続に続けて要求し、Connection: close で close_notify を送って閉じる") {
	HttpServerOptions options;
	options.routes = { { "GET", "/ping", [](RequestContext&) -> Reply { return "pong"; } } };
	TlsFixture f(std::move(options));

	RawTlsClient client(f.port);
	client.send("GET /ping HTTP/1.1\r\nHost: localhost\r\n\r\n");
	CHECK(client.read_until("pong", 1).find("pong") != std::string::npos);
	client.send("GET /ping HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
	CHECK(client.read_until("pong", 1).find("pong") != std::string::npos);
	//サーバは close_notify を送ってから閉じる。SSL_read は 0 (ZERO_RETURN) を返す
	char buf[16];
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	int r = -1;
	while (std::chrono::steady_clock::now() < deadline) {
		if (SSL_pending(client.ssl) == 0 && wait_socket(client.fd, kRead, 1000) == 0) continue;
		r = SSL_read(client.ssl, buf, sizeof(buf));
		if (r < 0 && SSL_get_error(client.ssl, r) == SSL_ERROR_WANT_READ) continue;
		break;
	}
	CHECK_EQ(r, 0);
	CHECK_EQ(SSL_get_error(client.ssl, r), SSL_ERROR_ZERO_RETURN);
}

TEST(tls_handshake_timeout, "TLS: ハンドシェイクをしない相手・TLS でない入力は閉じる") {
	HttpServerOptions options;
	options.request_timeout_ms = 300;
	options.routes = { { "GET", "/ping", [](RequestContext&) -> Reply { return "pong"; } } };
	TlsFixture f(std::move(options));

	{
		RawTlsClient silent(f.port, false);
		char buf[16];
		CHECK(wait_socket(silent.fd, kRead, 5000) != 0);
		CHECK(socket_recv(silent.fd, buf, sizeof(buf)) <= 0);
	}
	{
		RawTlsClient garbage(f.port, false);
		const std::string junk = "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n";
		CHECK(socket_send(garbage.fd, junk.data(), junk.size()) > 0);
		char buf[256];
		CHECK(wait_socket(garbage.fd, kRead, 5000) != 0);
		const long n = socket_recv(garbage.fd, buf, sizeof(buf));
		//alert (TLS のレコード 0x15) を送って閉じるか、そのまま閉じる。HTTP の応答は返さない
		CHECK(n <= 0 || static_cast<unsigned char>(buf[0]) == 0x15);
	}
	//待ち受けは生きている
	CHECK_EQ(f.request("GET", "/ping").body, "pong");
}

TEST(tls_context_errors, "TLS: 読めない PEM・対でない鍵・空の入力は from_pem が拒否する") {
	const Pem a = make_self_signed();
	const Pem b = make_self_signed();
	CHECK(TlsServerContext::from_pem(a.certificate, a.private_key) != nullptr);
	//中間 CA を続けて並べたチェーンも受ける
	CHECK(TlsServerContext::from_pem(a.certificate + b.certificate, a.private_key) != nullptr);
	CHECK_THROWS(TlsServerContext::from_pem(a.certificate, b.private_key));
	CHECK_THROWS(TlsServerContext::from_pem("", a.private_key));
	CHECK_THROWS(TlsServerContext::from_pem(a.certificate, ""));
	CHECK_THROWS(TlsServerContext::from_pem("not a pem", a.private_key));
	CHECK_THROWS(TlsServerContext::from_pem(a.certificate, "not a pem"));
	CHECK_THROWS(TlsServerContext::from_pem(std::string(300 * 1024, 'A'), a.private_key));
}

namespace {

HttpServerOptions echo_options() {
	HttpServerOptions options;
	WebSocketUpgradeOptions ws;
	ws.max_payload = 2 * 1024 * 1024;
	ws.authorize = [](const RequestHead&, std::string_view) -> std::optional<Json> { return Json(); };
	ws.on_connection = [](const std::shared_ptr<WebSocket>& socket, const RequestHead& request, const Json&) {
		socket->send("host " + request.headers.get("host"));	//101 の直後。クライアントは先読みとして受け取りうる
		socket->on_message = [raw = socket.get()](std::string_view data, bool) { raw->send(data); };
	};
	options.websocket_upgrade = std::move(ws);
	return options;
}

struct WssOutcome {
	bool opened = false;
	std::string error;
	std::vector<std::string> messages;
	int close_code = 0;
};

//1 回つなぎ、sent をすべて送って、echo がそろったら閉じる
WssOutcome wss_once(const std::string& url, const std::string& ca_file, const std::vector<std::string>& sent = {}, int timeout_ms = 5000) {
	LoopThread lt;
	WssOutcome out;
	std::promise<void> closed;
	auto done = closed.get_future();
	std::shared_ptr<WebSocket> ws;
	lt.loop().dispatch_sync([&] {
		WebSocketClientOptions options;
		options.max_payload = 2 * 1024 * 1024;
		options.connect_timeout_ms = timeout_ms;
		options.ca_file = ca_file;
		ws = connect_websocket(lt.loop(), url, options);
		ws->on_open = [&] {
			out.opened = true;
			for (const std::string& text : sent) ws->send(text);
		};
		ws->on_message = [&](std::string_view data, bool) {
			out.messages.emplace_back(data);
			if (out.messages.size() == sent.size() + 1) ws->close();
		};
		ws->on_error = [&](const std::string& message) { out.error = message; };
		ws->on_close = [&](int code, std::string_view) {
			out.close_code = code;
			closed.set_value();
		};
	});
	CHECK(done.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
	lt.loop().dispatch_sync([&] { ws->terminate(); ws.reset(); });
	return out;
}

}

TEST(tls_websocket_client, "TLS: wss:// のクライアントは、証明書を検証してから開き、大きなメッセージも往復できる") {
	TlsFixture f(echo_options());
	const std::string url = "wss://localhost:" + std::to_string(f.port) + "/ws";
	//TLS レコード (16 KB) と 1 回の受信 (64 KB) をまたぐ大きさ
	const std::vector<std::string> sent = { "hello", std::string(300 * 1024 + 7, 'x'), "bye" };
	const WssOutcome o = wss_once(url, f.ca.path.string(), sent);
	CHECK(o.opened);
	CHECK_EQ(o.error, "");
	CHECK_EQ(o.messages.size(), 4u);
	CHECK_EQ(o.messages.at(0), "host localhost:" + std::to_string(f.port));
	CHECK(std::vector<std::string>(o.messages.begin() + 1, o.messages.end()) == sent);
	CHECK_EQ(o.close_code, 1000);
}

TEST(tls_websocket_client_verification, "TLS: wss:// のクライアントは、信頼しない証明書・違う名前・TLS でない相手には開かず、理由を伝える") {
	TlsFixture f(echo_options());
	const std::string port = std::to_string(f.port);
	const WssOutcome untrusted = wss_once("wss://localhost:" + port + "/ws", "");
	CHECK(!untrusted.opened);
	CHECK(untrusted.error.find("certificate verification failed") != std::string::npos);
	CHECK_EQ(untrusted.close_code, 1006);
	CHECK(untrusted.messages.empty());

	//証明書は localhost のもの。IP アドレスでつなぐと一致しない
	const WssOutcome other = wss_once("wss://127.0.0.1:" + port + "/ws", f.ca.path.string());
	CHECK(!other.opened);
	CHECK(other.error.find("IP address mismatch") != std::string::npos);

	const WssOutcome missing = wss_once("wss://localhost:" + port + "/ws", f.ca.path.string() + ".none");
	CHECK(!missing.opened);
	CHECK(missing.error.find("cannot load CA certificates") != std::string::npos);

	LoopThread lt;
	HttpServerOptions impatient = echo_options();
	impatient.request_timeout_ms = 300;	//ClientHello は HTTP の要求として終わらない
	HttpServer plain(lt.loop(), std::move(impatient));
	const WssOutcome no_tls = wss_once("wss://localhost:" + std::to_string(plain.listen(0)) + "/ws", f.ca.path.string());
	CHECK(!no_tls.opened);
	CHECK(no_tls.error.find("tls: ") == 0 || no_tls.error == "connection closed during handshake");
	plain.close();

	//平文のクライアントは TLS のサーバに開けない
	CHECK(!wss_once("ws://localhost:" + port + "/ws", "").opened);
}

TEST(tls_websocket_client_timeout, "TLS: ハンドシェイクを返さない相手には、connect_timeout_ms で失敗する") {
	const Listener silent = listen_tcp("127.0.0.1", 0);
	const auto started = std::chrono::steady_clock::now();
	const WssOutcome o = wss_once("wss://127.0.0.1:" + std::to_string(silent.port) + "/ws", "", {}, 300);
	CHECK(!o.opened);
	CHECK_EQ(o.error, "connect timeout");
	CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(3));
	close_socket(silent.fd);
}
