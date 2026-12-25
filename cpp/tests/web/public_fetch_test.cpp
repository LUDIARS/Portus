// Domain: web-source
#include "portus/web/net/public_fetch.hpp"

#include <atomic>
#include <map>
#include <thread>

#include "canned_server.hpp"
#include "portus/web/net/fetch_error.hpp"
#include "check_text.hpp"

using namespace portus::web;
using net::IpAddress;
using testing::CannedServer;

namespace {

//名前は表で引き、つなぐ先だけを手元の相手に読み替える。つなごうとしたアドレスを覚えておく
struct FakeNetwork {
	std::map<std::string, std::vector<std::string>> names;
	std::vector<std::string> looked_up;
	std::vector<std::string> connected;

	net::PublicNetwork to(const CannedServer& server) {
		net::PublicNetwork network;
		network.lookup = [this](const std::string& host) {
			looked_up.push_back(host);
			std::vector<IpAddress> out;
			for (const std::string& text : names[host]) out.push_back(*net::parse_ip_address(text));
			return out;
		};
		network.connect = [this, port = server.port()](const IpAddress& address, int, const net::Patience& patience) {
			connected.push_back(net::ip_address_text(address));
			return net::connect_to(*net::parse_ip_address("127.0.0.1"), port, patience);
		};
		return network;
	}
};

std::string ok(const std::string& body, const std::string& headers = "Content-Type: text/html\r\n") {
	return "HTTP/1.1 200 OK\r\n" + headers + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

std::string redirect(const std::string& location) {
	return "HTTP/1.1 302 Found\r\nLocation: " + location + "\r\nContent-Length: 0\r\n\r\n";
}

//失敗したときの文面。成功したら "(ok)"
std::string failure(const std::string& url, const net::PublicFetchOptions& options, const net::PublicNetwork& network) {
	try {
		(void)net::fetch_public_text(url, options, network);
	} catch (const std::exception& error) {
		return error.what();
	}
	return "(ok)";
}

bool contains(const std::string& text, std::string_view part) {
	return text.find(part) != std::string::npos;
}

}

TEST(public_fetch_pinned, "外の取得: 名前は 1 度だけ引き、調べたアドレスへつなぐ") {
	CannedServer server({ ok("<title>ok</title>") });
	FakeNetwork fake{ .names = { { "example.test", { "8.8.8.8", "1.1.1.1" } } }, .looked_up = {}, .connected = {} };
	const net::PublicText page = net::fetch_public_text("http://example.test/a?b=1#c", {}, fake.to(server));
	CHECK_STR(page.text, "<title>ok</title>");
	CHECK_EQ(fake.looked_up.size(), std::size_t{ 1 });
	CHECK_EQ(fake.connected, std::vector<std::string>{ "8.8.8.8" });
	const std::string request = server.requests().at(0);
	CHECK(request.starts_with("GET /a?b=1 HTTP/1.1\r\n"));
	CHECK(contains(request, "\r\nHost: example.test\r\n"));
	CHECK(contains(request, "\r\nAccept-Encoding: identity\r\n"));
}

TEST(public_fetch_blocked, "外の取得: 公開でないアドレスが 1 つでも混ざれば、つなぐ前に断る") {
	CannedServer server({});
	FakeNetwork fake{ .names = { { "mixed.test", { "8.8.8.8", "127.0.0.1" } }, { "none.test", {} } }, .looked_up = {}, .connected = {} };
	for (const char* url : { "http://mixed.test/", "http://none.test/", "http://127.0.0.1/", "http://[::1]/", "http://2130706433/" }) {
		CHECK_STR(failure(url, {}, fake.to(server)), "URL resolves to a non-public address");
	}
	CHECK_STR(failure("http://user:pass@mixed.test/", {}, fake.to(server)), "only credential-free HTTP(S) URLs are allowed");
	CHECK_STR(failure("file:///etc/passwd", {}, fake.to(server)), "only credential-free HTTP(S) URLs are allowed");
	CHECK(fake.connected.empty());
}

TEST(public_fetch_redirect, "外の取得: 転送のたびに調べ直し、別の出所へは鍵を渡さない") {
	CannedServer server({ redirect("/second"), redirect("http://other.test/third"), ok("done") });
	FakeNetwork fake{ .names = { { "first.test", { "8.8.8.8" } }, { "other.test", { "1.1.1.1" } } }, .looked_up = {}, .connected = {} };
	net::PublicFetchOptions options;
	options.extra_headers = { { "Authorization", "fake" } };
	const net::PublicText page = net::fetch_public_text("http://first.test/", options, fake.to(server));
	CHECK_STR(page.final_url, "http://other.test/third");
	const std::vector<std::string> requests = server.requests();
	CHECK(contains(requests.at(0), "Authorization: fake"));
	CHECK(contains(requests.at(1), "Authorization: fake"));
	CHECK(!contains(requests.at(2), "Authorization"));

	CannedServer inward({ redirect("http://127.0.0.1/admin") });
	fake.connected.clear();
	CHECK_STR(failure("http://first.test/", {}, fake.to(inward)), "URL resolves to a non-public address");
	CHECK_EQ(fake.connected.size(), std::size_t{ 1 });
}

TEST(public_fetch_limits, "外の取得: 大きさの上限を、長さの書き方によらず守る") {
	FakeNetwork fake{ .names = { { "a.test", { "8.8.8.8" } } }, .looked_up = {}, .connected = {} };
	net::PublicFetchOptions options;
	options.max_bytes = 3;
	const auto result = [&](const std::string& response) {
		CannedServer server({ response });
		return failure("http://a.test/", options, fake.to(server));
	};
	CHECK_STR(result(ok("123")), "(ok)");
	CHECK_STR(result(ok("1234")), "response too large: 4 bytes");
	CHECK_STR(result("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n12\r\n1;x\r\n3\r\n0\r\nT: 1\r\n\r\n"), "(ok)");
	CHECK_STR(result("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\n12\r\nffffffff\r\n"), "response too large: more than 3 bytes");
	CHECK_STR(result("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n"), "invalid chunk");
	CHECK_STR(result("HTTP/1.1 200 OK\r\n\r\n123"), "(ok)");
	CHECK_STR(result("HTTP/1.1 200 OK\r\n\r\n1234"), "response too large: more than 3 bytes");
	CHECK_STR(result("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\n1"), "aborted");
	CHECK_STR(result("HTTP/1.1 100 Continue\r\n\r\n" + ok("1")), "(ok)");
	CHECK_STR(result("nonsense\r\n\r\n"), "invalid response");
}

TEST(public_fetch_gives_up, "外の取得: 返事の無い相手は、時間切れか停止で打ち切る") {
	FakeNetwork fake{ .names = { { "a.test", { "8.8.8.8" } } }, .looked_up = {}, .connected = {} };
	net::PublicFetchOptions options;
	options.timeout = std::chrono::milliseconds(150);
	CannedServer silent({ "", "" });
	CHECK_STR(failure("http://a.test/", options, fake.to(silent)), "The operation was aborted");

	const auto stopping = std::make_shared<std::atomic<bool>>(false);
	options.timeout = std::chrono::seconds(30);
	options.cancel = stopping;
	std::thread stopper([&] {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		*stopping = true;
	});
	const auto started = std::chrono::steady_clock::now();
	CHECK_STR(failure("http://a.test/", options, fake.to(silent)), "The operation was aborted");
	CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(10));
	stopper.join();
}
