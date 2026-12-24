// Domain: external-clients
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "portus/http.hpp"
#include "portus/id.hpp"
#include "portus/net.hpp"
#include "portus/socket.hpp"
#include "test.hpp"

#include "../src/core/socket_wait.hpp"
#include "../src/net/cancel_wait.hpp"

using namespace portus;

namespace {

//要求を読み捨てて、決まったバイト列を返すだけのサーバ
struct CannedServer {
	Listener listener;
	std::thread thread;
	std::atomic<bool> stop{false};
	std::string response;
	bool close_after = true;

	explicit CannedServer(std::string response_, bool close_after_ = true)
		: listener(listen_tcp("127.0.0.1", 0)), response(std::move(response_)), close_after(close_after_) {
		thread = std::thread([this] { serve(); });
	}
	~CannedServer() {
		stop = true;
		thread.join();
		close_socket(listener.fd);
	}
	std::string url() const { return "http://127.0.0.1:" + std::to_string(listener.port) + "/x"; }

	void serve() {
		std::vector<socket_t> held;
		while (!stop) {
			if (!wait_socket(listener.fd, kRead, 20)) continue;
			const socket_t fd = accept_tcp(listener.fd, nullptr);
			if (fd == kInvalidSocket) continue;
			std::string in;
			char buf[4096];
			while (in.find("\r\n\r\n") == std::string::npos && wait_socket(fd, kRead, 1000)) {
				const long n = socket_recv(fd, buf, sizeof(buf));
				if (n <= 0) break;
				in.append(buf, static_cast<std::size_t>(n));
			}
			socket_send(fd, response.data(), response.size());
			if (close_after) close_socket(fd);
			else held.push_back(fd);
		}
		for (const socket_t fd : held) close_socket(fd);
	}
};

std::string error_of(const std::string& url, const FetchRequest& req = {}) {
	try {
		fetch(url, req);
	} catch (const FetchError& ex) {
		return ex.what();
	}
	return "";
}

}

TEST(fetch_json_roundtrip, "fetch: JSON の往復と、2xx 以外の扱い (本文は 500 バイトまで)") {
	LoopThread lt;
	HttpServerOptions options;
	options.routes = {
		{ "POST", "/api", [](RequestContext& ctx) -> Reply {
			return Json::object({ { "echo", ctx.query.at("msg") }, { "type", ctx.headers.get("content-type") }, { "auth", ctx.headers.get("authorization") } });
		} },
		{ "GET", "/empty", [](RequestContext&) -> Reply { return Reply::no_content(); } },
		{ "GET", "/fail", [](RequestContext&) -> Reply { return text(std::string(2000, 'e'), 502); } },
	};
	HttpServer server(lt.loop(), std::move(options));
	const std::string base = "http://127.0.0.1:" + std::to_string(server.listen(0));

	JsonRequest req;
	req.headers = { { "Authorization", "Bearer t" } };
	req.body = Json::object({ { "msg", "こんにちは" } });
	const Json res = fetch_json(base + "/api", req);
	CHECK_EQ(res.at("echo").as_string(), "こんにちは");
	CHECK_EQ(res.at("type").as_string(), "application/json");
	CHECK_EQ(res.at("auth").as_string(), "Bearer t");
	CHECK(fetch_json(base + "/empty").is_null());

	bool caught = false;
	try {
		fetch_json(base + "/fail");
	} catch (const HttpError& ex) {
		caught = ex.status == 502 && ex.body.size() == 500;
	}
	CHECK(caught);
	server.close();
}

TEST(fetch_framing, "fetch: chunked / 長さ指定なしの応答を読み、上限超過と途中切断は失敗にする") {
	{
		CannedServer s("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n6;ext=1\r\n world\r\n0\r\nX-Trailer: 1\r\n\r\n");
		CHECK_EQ(fetch(s.url()).body, "hello world");
	}
	{
		CannedServer s("HTTP/1.1 200 OK\r\n\r\nuntil close");
		CHECK_EQ(fetch(s.url()).body, "until close");
	}
	{
		CannedServer s("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\nok");
		const FetchResponse r = fetch(s.url());
		CHECK_EQ(r.status, 201);
		CHECK_EQ(r.body, "ok");
	}
	{
		CannedServer s("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nshort");
		CHECK_EQ(error_of(s.url()), "response truncated");
	}
	{
		CannedServer s("HTTP/1.1 200 OK\r\nContent-Length: 5000\r\n\r\n" + std::string(5000, 'x'));
		FetchRequest req;
		req.max_response_bytes = 1000;
		CHECK_EQ(error_of(s.url(), req), "response too large");
	}
	{
		CannedServer s("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n");
		CHECK_EQ(error_of(s.url()), "invalid chunk");
	}
}

TEST(fetch_no_redirect, "fetch: リダイレクトには従わない") {
	CannedServer s("HTTP/1.1 302 Found\r\nLocation: http://169.254.169.254/latest/meta-data/\r\nContent-Length: 0\r\n\r\n");
	CHECK_EQ(error_of(s.url()), "redirect not allowed (302)");
}

TEST(fetch_return_redirects, "fetch: return_redirects なら 3xx の頭だけを返し、転送先には行かない") {
	CannedServer s("HTTP/1.1 302 Found\r\nLocation: https://objects.example/asset?x=1\r\nContent-Length: 5\r\n\r\nhello");
	FetchRequest req;
	req.return_redirects = true;
	const FetchResponse res = fetch(s.url(), req);
	CHECK_EQ(res.status, 302);
	CHECK_EQ(res.headers.get("location"), std::string("https://objects.example/asset?x=1"));
	CHECK(res.body.empty());
	CHECK(!res.ok());
}

TEST(fetch_return_redirects_keeps_304, "fetch: return_redirects でも 304 はふつうの応答のまま") {
	CannedServer s("HTTP/1.1 304 Not Modified\r\nETag: \"a\"\r\n\r\n");
	FetchRequest req;
	req.return_redirects = true;
	const FetchResponse res = fetch(s.url(), req);
	CHECK_EQ(res.status, 304);
	CHECK_EQ(res.headers.get("etag"), std::string("\"a\""));
}

TEST(fetch_timeout,"fetch: 応答が来なければ時間で打ち切る") {
	CannedServer s("", false);
	FetchRequest req;
	req.timeout_ms = 200;
	const auto started = std::chrono::steady_clock::now();
	CHECK_EQ(error_of(s.url(), req), "timeout");
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
	CHECK(ms >= 150 && ms < 2000);
}

TEST(fetch_invalid_input, "fetch: 不正な URL・ヘッダ・パス要素を送る前に弾く") {
	CHECK_THROWS(fetch("ftp://example.com/"));
	CHECK_THROWS(fetch("http://user:pw@example.com/"));
	FetchRequest req;
	req.headers = { { "X-A", "a\r\nX-Injected: 1" } };
	CHECK_THROWS(fetch("http://127.0.0.1:1/", req));
	CHECK_EQ(path_segment("gemini-1.5-pro", "model"), "gemini-1.5-pro");
	CHECK_THROWS(path_segment("../x", "model"));
	CHECK_THROWS(path_segment("", "model"));
}

namespace {

//自己署名証明書 (SAN: localhost) を持つ TLS サーバ。接続ごとに 1 応答を返す
struct TlsServer {
	Listener listener;
	std::thread thread;
	std::atomic<bool> stop{false};
	SSL_CTX* ctx = nullptr;
	std::filesystem::path ca_file;

	TlsServer() : listener(listen_tcp("127.0.0.1", 0)) {
		EVP_PKEY* key = EVP_EC_gen("P-256");
		X509* cert = X509_new();
		X509_set_version(cert, 2);
		ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
		X509_gmtime_adj(X509_getm_notBefore(cert), -3600);
		X509_gmtime_adj(X509_getm_notAfter(cert), 3600);
		X509_set_pubkey(cert, key);
		X509_NAME* name = X509_get_subject_name(cert);
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
		X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
		X509_set_issuer_name(cert, name);
		X509V3_CTX v3;
		X509V3_set_ctx_nodb(&v3);
		X509V3_set_ctx(&v3, cert, cert, nullptr, nullptr, 0);
		X509_EXTENSION* san = X509V3_EXT_conf_nid(nullptr, &v3, NID_subject_alt_name, "DNS:localhost");
		X509_add_ext(cert, san, -1);
		X509_EXTENSION_free(san);
		X509_sign(cert, key, EVP_sha256());

		//PEM はメモリ BIO に書いてから、ファイルへはこちらの C++ ランタイムで書く。
		//  Windows では OpenSSL が別 DLL で C ランタイムも別なので、こちらの FILE* を渡すと
		//  (PEM_write_X509 など *_fp 系) applink が無い限り OPENSSL_Uplink でプロセスが落ちる
		ca_file = std::filesystem::temp_directory_path() / ("portus-ca-" + uuidv4() + ".pem");
		BIO* mem = BIO_new(BIO_s_mem());
		PEM_write_bio_X509(mem, cert);
		char* pem = nullptr;
		const long pem_len = BIO_get_mem_data(mem, &pem);
		std::ofstream(ca_file, std::ios::binary).write(pem, pem_len);
		BIO_free(mem);

		ctx = SSL_CTX_new(TLS_server_method());
		SSL_CTX_use_certificate(ctx, cert);
		SSL_CTX_use_PrivateKey(ctx, key);
		X509_free(cert);
		EVP_PKEY_free(key);
		thread = std::thread([this] { serve(); });
	}
	~TlsServer() {
		stop = true;
		thread.join();
		close_socket(listener.fd);
		SSL_CTX_free(ctx);
		std::filesystem::remove(ca_file);
	}

	void serve() {
		while (!stop) {
			if (!wait_socket(listener.fd, kRead, 20)) continue;
			const socket_t fd = accept_tcp(listener.fd, nullptr);
			if (fd == kInvalidSocket) continue;
			SSL* ssl = SSL_new(ctx);
			SSL_set_fd(ssl, static_cast<int>(fd));	//Windows の SOCKET を int にする理由は src/net/channel.cpp を参照

			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			const auto pump = [&](const std::function<int()>& step) {
				while (std::chrono::steady_clock::now() < deadline) {
					const int r = step();
					if (r > 0) return r;
					const int err = SSL_get_error(ssl, r);
					if (err == SSL_ERROR_WANT_READ) wait_socket(fd, kRead, 50);
					else if (err == SSL_ERROR_WANT_WRITE) wait_socket(fd, kWrite, 50);
					else return -1;
				}
				return -1;
			};
			char buf[4096];
			const char* response = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecure";
			if (pump([&] { return SSL_accept(ssl); }) > 0 && pump([&] { return SSL_read(ssl, buf, sizeof(buf)); }) > 0) {
				pump([&] { return SSL_write(ssl, response, static_cast<int>(std::strlen(response))); });
				SSL_shutdown(ssl);
			}
			SSL_free(ssl);
			close_socket(fd);
		}
	}
};

}

TEST(fetch_tls, "fetch: https は証明書の連鎖とホスト名を検証する") {
	TlsServer server;
	const std::string port = std::to_string(server.listener.port);

	FetchRequest trusted;
	trusted.ca_file = server.ca_file.string();
	trusted.timeout_ms = 5000;
	const FetchResponse ok = fetch("https://localhost:" + port + "/", trusted);
	CHECK_EQ(ok.status, 200);
	CHECK_EQ(ok.body, "secure");

	//信頼していない発行元 (既定の CA ストアには自己署名証明書が無い)
	FetchRequest untrusted;
	untrusted.timeout_ms = 5000;
	CHECK(error_of("https://localhost:" + port + "/", untrusted).find("certificate verification failed") != std::string::npos);

	//発行元は信頼しているが、証明書の名前が接続先と違う
	CHECK(error_of("https://127.0.0.1:" + port + "/", trusted).find("certificate verification failed") != std::string::npos);

	FetchRequest missing;
	missing.ca_file = "/no/such/ca.pem";
	CHECK(error_of("https://localhost:" + port + "/", missing).find("cannot load CA") != std::string::npos);
}

namespace {

//delay_ms 後に別のスレッドから印を立てる。破棄で合流する
struct CancelLater {
	std::shared_ptr<std::atomic<bool>> flag = std::make_shared<std::atomic<bool>>(false);
	std::thread thread;

	explicit CancelLater(int delay_ms) {
		std::shared_ptr<std::atomic<bool>> f = flag;
		thread = std::thread([f, delay_ms] {
			std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
			f->store(true);
		});
	}
	~CancelLater() { thread.join(); }
};

//fetch の失敗の種類と、戻るまでの時間
struct Attempt {
	bool cancelled = false;	//FetchCancelled で戻った
	std::string error;
	long long ms = 0;
};

Attempt attempt(const std::string& url, const FetchRequest& req) {
	Attempt a;
	const auto started = std::chrono::steady_clock::now();
	try {
		fetch(url, req);
	} catch (const FetchCancelled& ex) {
		a.cancelled = true;
		a.error = ex.what();
	} catch (const FetchError& ex) {
		a.error = ex.what();
	}
	a.ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
	return a;
}

}

TEST(fetch_cancel_waiting_head, "fetch: 応答の頭を待つ間に印が立てば、期限を待たずに FetchCancelled で戻る") {
	CannedServer s("", false);	//受け付けて何も返さない
	CancelLater later(150);
	FetchRequest req;
	req.timeout_ms = 10000;
	req.cancel = later.flag;
	const Attempt a = attempt(s.url(), req);
	CHECK(a.cancelled);
	CHECK_EQ(a.error, "cancelled");
	CHECK(a.ms >= 100 && a.ms < 2000);
}

TEST(fetch_cancel_reading_body, "fetch: 本文の途中で止まった応答も、印で打ち切れる") {
	CannedServer s("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\npartial", false);
	CancelLater later(150);
	FetchRequest req;
	req.timeout_ms = 10000;
	req.cancel = later.flag;
	const Attempt a = attempt(s.url(), req);
	CHECK(a.cancelled);
	CHECK(a.ms < 2000);
}

TEST(fetch_cancel_tls_handshake, "fetch: TLS ハンドシェイクの待ちも、印で打ち切れる") {
	CannedServer s("", false);	//TLS を話さない相手。ClientHello への返事が来ない
	CancelLater later(150);
	FetchRequest req;
	req.timeout_ms = 10000;
	req.cancel = later.flag;
	const Attempt a = attempt("https://127.0.0.1:" + std::to_string(s.listener.port) + "/x", req);
	CHECK(a.cancelled);
	CHECK(a.ms < 2000);
}

TEST(fetch_cancel_before_start, "fetch: 始める前に印が立っていれば繋ぎに行かない (fetch_json も同じ印を渡す)") {
	const Listener l = listen_tcp("127.0.0.1", 0);
	close_socket(l.fd);	//誰も待っていないポート。繋ぎに行けば "cannot connect" になる
	const std::string url = "http://127.0.0.1:" + std::to_string(l.port) + "/";
	const auto flag = std::make_shared<std::atomic<bool>>(true);

	FetchRequest req;
	req.cancel = flag;
	const Attempt a = attempt(url, req);
	CHECK(a.cancelled);
	CHECK_EQ(a.error, "cancelled");

	JsonRequest json_req;
	json_req.cancel = flag;
	bool json_cancelled = false;
	try {
		fetch_json(url, json_req);
	} catch (const FetchCancelled&) {
		json_cancelled = true;
	}
	CHECK(json_cancelled);

	//引数の誤りは取り消しより先に知らせる (FetchCancelled が出れば、テストの枠が失敗として数える)
	bool invalid = false;
	try {
		fetch("ftp://example.com/", req);
	} catch (const std::invalid_argument&) {
		invalid = true;
	}
	CHECK(invalid);
}

TEST(fetch_cancel_unset_keeps_behavior, "fetch: 印が立たなければ、ふつうに受け取り、timeout_ms でも従来どおり打ち切る") {
	const auto flag = std::make_shared<std::atomic<bool>>(false);
	{
		CannedServer s("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
		FetchRequest req;
		req.cancel = flag;
		CHECK_EQ(fetch(s.url(), req).body, "ok");
	}
	{
		CannedServer s("", false);
		FetchRequest req;
		req.timeout_ms = 200;
		req.cancel = flag;
		const Attempt a = attempt(s.url(), req);
		CHECK(!a.cancelled);
		CHECK_EQ(a.error, "timeout");
		CHECK(a.ms >= 150 && a.ms < 2000);
	}
}

TEST(fetch_cancel_shared_flag, "fetch: 1 つの印で、進行中の複数の呼び出しをまとめて打ち切る (停止時の dispose)") {
	CannedServer first("", false);
	CannedServer second("", false);
	const auto flag = std::make_shared<std::atomic<bool>>(false);
	FetchRequest req;
	req.timeout_ms = 10000;
	req.cancel = flag;

	std::atomic<int> cancelled{0};
	std::thread a([&] {
		if (attempt(first.url(), req).cancelled) ++cancelled;
	});
	std::thread b([&] {
		if (attempt(second.url(), req).cancelled) ++cancelled;
	});
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	flag->store(true);
	a.join();
	b.join();
	CHECK_EQ(cancelled.load(), 2);
}

#ifdef _WIN32
//WSAPoll は有効なソケットを 1 つも渡されないと失敗する (WSAEINVAL)。POSIX の poll は負の fd を無視して期限まで待つだけで、
//  失敗を作れないので Windows だけで確かめる。poll の失敗を「区切りが尽きた」と読むと、期限 (3 秒) まで空回りしてから戻る
TEST(fetch_wait_poll_failure, "fetch の待ち: poll 自体が失敗したら待ち直さず、期限を待たずに戻る (印の有無とも)") {
	CHECK(wait_socket_status(kInvalidSocket, kRead, 3000).status != SocketWaitStatus::Idle);

	const auto flag = std::make_shared<std::atomic<bool>>(false);
	const std::atomic<bool>* const cancels[] = { nullptr, flag.get() };
	for (const std::atomic<bool>* cancel : cancels) {
		const auto started = std::chrono::steady_clock::now();
		std::string error;
		try {
			wait_socket_until(kInvalidSocket, kRead, started + std::chrono::seconds(3), cancel);
		} catch (const FetchError& ex) {
			error = ex.what();
		}
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
		CHECK(ms < 1000);
		CHECK(error.empty() || error == "timeout");	//poll の失敗は従来どおり timeout として知らせる
	}
}
#endif

TEST(fetch_ignore_body, "fetch: ignore_body なら頭だけで返り、本文が途中で切れても、終わらなくても失敗にしない") {
	const std::string half = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\nX-Kept: yes\r\n\r\nhalf";
	FetchRequest request;
	request.timeout_ms = 3000;
	CannedServer cut(half);
	CHECK_THROWS(fetch(cut.url(), request));
	request.ignore_body = true;
	CannedServer open(half, false);
	for (const CannedServer* server : { &cut, &open }) {
		const FetchResponse r = fetch(server->url(), request);
		CHECK_EQ(r.status, 200);
		CHECK_EQ(r.headers.get("x-kept"), "yes");
		CHECK(r.body.empty());
	}
	CannedServer broken("HTTP/1.1 200 OK\r\nX-");
	CHECK_THROWS(fetch(broken.url(), request));	//頭が届いていなければ失敗
}
