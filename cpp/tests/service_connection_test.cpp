// Domain: service-connection
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "portus/cbor.hpp"
#include "service_fixture.hpp"
#include "test.hpp"

using namespace portus;
using namespace testing;

namespace {

constexpr std::uint16_t kEcho = 0x7101;
constexpr std::uint16_t kRefuse = 0x7102;
constexpr std::uint16_t kThrow = 0x7103;
constexpr std::uint16_t kSlow = 0x7104;
constexpr std::uint16_t kNeedsUser = 0x7105;
constexpr std::uint16_t kUnsendable = 0x7106;
constexpr const char* kGood = "service:concordia";

//閉じた門。開けるまで、通る者を待たせる
struct Gate {
	std::mutex mu;
	std::condition_variable cv;
	bool is_open = false;
	std::atomic<int> waiting{ 0 };

	void pass() {
		++waiting;
		std::unique_lock<std::mutex> lock(mu);
		cv.wait(lock, [this] { return is_open; });
	}
	void open() {
		std::lock_guard<std::mutex> lock(mu);
		is_open = true;
		cv.notify_all();
	}
};

struct ServerFixture {
	ServiceKeys keys;
	LoopThread lt;
	Gate gate;
	std::unique_ptr<ServiceServer> server;
	int port = 0;

	explicit ServerFixture(const std::function<void(ServiceServerOptions&)>& adjust = {}, ServiceAuthenticator authenticate = check_test_credentials) {
		ServiceServerOptions options = server_options(keys);
		if (adjust) adjust(options);
		auto made = ServiceServer::create(lt.loop(), std::move(options), std::move(authenticate));
		if (!made.server) throw std::runtime_error(made.problem);
		server = std::move(made.server);
		const auto add = [&](std::uint16_t operation, bool needs_subject, std::function<ServiceAnswer(const ServiceCaller&, const Json&)> handle) {
			CHECK(server->add(ServiceOperation{ operation, 1, needs_subject, kTestErrors, std::move(handle) }));
		};
		add(kEcho, false, [](const ServiceCaller& caller, const Json& params) -> ServiceAnswer {
			return Json::object({ { "service", caller.service }, { "subject", caller.subject }, { "params", params } });
		});
		add(kRefuse, false, [](const ServiceCaller&, const Json&) -> ServiceAnswer { return ServiceFailure{ 0x7200, true, "あとで", Json::array({ 1 }) }; });
		add(kThrow, false, [](const ServiceCaller&, const Json&) -> ServiceAnswer { throw std::runtime_error("secret detail"); });
		add(kSlow, false, [this](const ServiceCaller&, const Json& params) -> ServiceAnswer {
			gate.pass();
			return params;
		});
		add(kNeedsUser, true, [](const ServiceCaller& caller, const Json&) -> ServiceAnswer { return Json::object({ { "subject", caller.subject } }); });
		add(kUnsendable, false, [](const ServiceCaller&, const Json&) -> ServiceAnswer { return Json::object({ { "half", 0.5 } }); });
		port = server->listen(0);
	}
	~ServerFixture() {
		gate.open();
		server->close();
	}
};

struct ClientFixture {
	LoopThread lt;
	std::atomic<int> connected{ 0 };
	std::atomic<int> disconnected{ 0 };
	std::mutex mu;
	std::string last_reason;
	std::unique_ptr<ServiceClient> client;	//on_state が上の項目を使うので、先に壊れるように最後に置く

	ClientFixture(const ServiceKeys& keys, int port, const std::function<void(ServiceClientOptions&)>& adjust = {}) {
		ServiceClientOptions options = client_options(keys, port);
		if (adjust) adjust(options);
		auto made = ServiceClient::create(lt.loop(), std::move(options));
		if (!made.client) throw std::runtime_error(made.problem);
		client = std::move(made.client);
	}
	void start() {
		client->start([this](bool up, const std::string& reason) {
			std::lock_guard<std::mutex> lock(mu);
			last_reason = reason;
			++(up ? connected : disconnected);
		});
	}
	ServiceOutcome call(std::uint16_t operation, Json params = Json::object(), std::string subject = {}, int timeout_ms = 5000) {
		return client->call_and_wait({ operation, 1, std::move(params), std::move(subject), timeout_ms });
	}
};

using Kind = ServiceOutcome::Kind;

std::uint16_t error_code(const ServiceFrame& frame) {
	const auto error = decode_service_error(frame.body);
	return frame.kind == ServiceFrameKind::error && error ? error->code : std::uint16_t{ 0 };
}

}

TEST(service_call, "サービス間: 要求に答え、断った理由・例外・送れない答えも番号で返す") {
	ServerFixture server;
	ClientFixture client(server.keys, server.port);
	client.start();

	const Json params = Json::object({ { "name", "予定" }, { "list", Json::array({ 1, true, nullptr }) }, { "big", std::string(300 * 1024, 'x') } });
	const ServiceOutcome echo = client.call(kEcho, params);
	CHECK(echo.kind == Kind::answered);
	CHECK_EQ(cbor(echo.data), cbor(Json::object({ { "service", "concordia" }, { "subject", "" }, { "params", params } })));	//map の並びは運ばない
	CHECK(client.call(kNeedsUser, Json::object(), "km").data == Json::object({ { "subject", "km" } }));

	const ServiceOutcome refused = client.call(kRefuse);
	CHECK(refused.kind == Kind::refused);
	CHECK(refused.failure == (ServiceFailure{ 0x7200, true, "あとで", Json::array({ 1 }) }));

	const ServiceOutcome thrown = client.call(kThrow);
	CHECK(thrown.failure == (ServiceFailure{ kTestErrors.unavailable, true, "the operation failed", Json::array() }));	//例外の中身は返さない
	const ServiceOutcome unsendable = client.call(kUnsendable);
	CHECK(unsendable.failure.code == kTestErrors.unavailable && !unsendable.failure.retryable);

	CHECK(client.call(0x7199).failure.code == kTransportOperationUnknown);
	CHECK(client.client->call_and_wait({ kEcho, 9, Json::object(), "", 5000 }).failure.code == kTestErrors.version_unsupported);
	CHECK(client.call(kNeedsUser).failure.code == kTestErrors.unauthenticated);
	CHECK(client.call(kEcho, Json::array()).kind == Kind::unsent);	//map でない params は送らない
	CHECK_EQ(client.connected.load(), 1);	//どれも、同じ接続のまま
	CHECK_EQ(client.disconnected.load(), 0);
}

TEST(service_request_order, "サービス間: 資格を確かめるまで params を読まず、順番どおりに最初の理由だけを返す") {
	std::atomic<int> asked{ 0 };
	ServerFixture server({}, [&](const ServiceCredentialsView& credentials) {
		++asked;
		CHECK_EQ(credentials.peer, "concordia");
		CHECK_EQ(credentials.peer_key_sha256.size(), 64u);
		return check_test_credentials(credentials);
	});
	RawPeer peer(server.keys, server.port);
	const std::string empty_map = cbor(Json::object());
	const std::string bad_cbor = "\xff";
	const auto code = [&](std::uint32_t id, const ServiceRequestView& request) {
		peer.request(id, request);
		const auto frames = peer.wait_frames(1);
		CHECK(frames.size() == 1 && frames[0].request_id == id);
		return frames.empty() ? std::uint16_t{ 0 } : error_code(frames[0]);
	};
	//資格を見る前に断るもの
	CHECK_EQ(code(1, { 0x7199, 9, "", "", bad_cbor }), kTransportOperationUnknown);
	CHECK_EQ(code(1, { kEcho, 9, "", "", bad_cbor }), kTestErrors.version_unsupported);
	CHECK_EQ(code(1, { kEcho, 1, "", "", bad_cbor }), kTestErrors.unauthenticated);
	CHECK_EQ(code(1, { kNeedsUser, 1, kGood, "", bad_cbor }), kTestErrors.unauthenticated);
	CHECK_EQ(asked.load(), 0);
	//資格で断るもの。params が壊れていても、理由は資格になる
	CHECK_EQ(code(2, { kEcho, 1, "nobody", "", bad_cbor }), kTestErrors.unauthenticated);
	CHECK_EQ(code(3, { kEcho, 1, "service:other", "", bad_cbor }), kTestErrors.unauthenticated);	//接続の相手と違う
	CHECK_EQ(code(4, { kEcho, 1, kGood, "expired", bad_cbor }), kTestErrors.unauthenticated);	//証明が読めないのを、利用者なしに読み替えない
	CHECK_EQ(code(5, { kEcho, 1, "down", "", bad_cbor }), kTestErrors.unavailable);
	CHECK_EQ(code(6, { kEcho, 1, "throw", "", bad_cbor }), kTestErrors.unavailable);
	//資格の後
	CHECK_EQ(code(7, { kEcho, 1, kGood, "", bad_cbor }), kTransportMalformed);
	CHECK_EQ(code(8, { kEcho, 1, kGood, "", cbor(Json::array()) }), kTransportMalformed);
	CHECK_EQ(code(9, { kEcho, 1, kGood, "", empty_map + empty_map }), kTransportMalformed);
	//前の要求が通っても、次の要求の資格は確かめ直す
	CHECK_EQ(code(10, { kEcho, 1, kGood, "", empty_map }), 0);
	CHECK_EQ(code(11, { kEcho, 1, "", "", empty_map }), kTestErrors.unauthenticated);
	//配置が合わない要求は error で答え、接続は保つ
	peer.send(encode_service_frame(ServiceFrameKind::request, 12, "\x71\x01\x00\x01\xff\xff").value());
	const auto frames = peer.wait_frames(1);
	CHECK(frames.size() == 1 && error_code(frames[0]) == kTransportMalformed);
	CHECK_EQ(code(13, { kEcho, 1, kGood, "", empty_map }), 0);
}

TEST(service_frame_violations, "サービス間: フレームの違反・server への push・待っている番号の重なりで、接続を切る") {
	ServerFixture server;
	const std::string request = encode_service_frame(ServiceFrameKind::request, 5, encode_service_request({ kSlow, 1, kGood, "", cbor(Json::object()) }).value()).value();
	const std::vector<std::string> violations = {
		std::string("\x00\x00\x00\x04\x01\x00\x00\x00\x01", 9),	//length が 5 未満
		std::string("\x7f\xff\xff\xff\x01\x00\x00\x00\x01", 9),	//上限を超える
		std::string("\x00\x00\x00\x05\x09\x00\x00\x00\x01", 9),	//未知の kind
		encode_service_frame(ServiceFrameKind::push, 1, cbor(Json::object())).value(),
		encode_service_frame(ServiceFrameKind::response, 1, cbor(Json::object())).value(),
		encode_service_frame(ServiceFrameKind::ping, 1, "x").value(),
		request + request,
	};
	for (const std::string& bytes : violations) {
		RawPeer peer(server.keys, server.port);
		peer.send(bytes);
		CHECK(peer.wait_closed());
	}
	RawPeer peer(server.keys, server.port);
	peer.send(encode_service_frame(ServiceFrameKind::ping, 77, "").value());
	const auto frames = peer.wait_frames(1);
	CHECK(frames.size() == 1 && frames[0].kind == ServiceFrameKind::pong && frames[0].request_id == 77 && frames[0].body.empty());
}

TEST(service_out_of_order, "サービス間: 後の要求の答えが先に返っても、番号で対応する") {
	ServerFixture server;
	ClientFixture client(server.keys, server.port);
	client.start();
	std::promise<ServiceOutcome> slow;
	client.client->call({ kSlow, 1, Json::object({ { "n", 1 } }), "", 5000 }, [&](ServiceOutcome outcome) { slow.set_value(std::move(outcome)); });
	CHECK(wait_until([&] { return server.gate.waiting.load() == 1; }));
	CHECK(client.call(kEcho, Json::object({ { "n", 2 } })).data.at("params") == Json::object({ { "n", 2 } }));
	server.gate.open();
	CHECK(slow.get_future().get().data == Json::object({ { "n", 1 } }));
}

TEST(service_timeouts, "サービス間: 時間切れは、送る前なら unsent、送った後なら unknown。遅れた答えは捨てて、接続は保つ") {
	ServerFixture server;
	ClientFixture client(server.keys, server.port);
	CHECK(client.call(kEcho, Json::object(), "", 50).kind == Kind::unsent);	//まだ始めていない
	client.start();
	const ServiceOutcome late = client.call(kSlow, Json::object(), "", 300);
	CHECK(late.kind == Kind::unknown);
	CHECK_EQ(late.reason, "timed out");
	server.gate.open();
	CHECK(client.call(kEcho).kind == Kind::answered);
	CHECK_EQ(client.disconnected.load(), 0);
}

TEST(service_auth_timeout, "サービス間: 資格の検証が時間内に終わらなければ unavailable で答え、後から通っても実行しない") {
	Gate verifying;
	std::atomic<bool> ran{ false };
	ServiceKeys keys;
	LoopThread lt;
	ServiceServerOptions options = server_options(keys);
	options.auth_timeout_ms = 100;
	auto made = ServiceServer::create(lt.loop(), std::move(options), [&](const ServiceCredentialsView& credentials) {
		verifying.pass();
		return check_test_credentials(credentials);
	});
	CHECK(made.server->add(ServiceOperation{ kEcho, 1, false, kTestErrors, [&](const ServiceCaller&, const Json&) -> ServiceAnswer {
		ran = true;
		return Json::object();
	} }));
	RawPeer peer(keys, made.server->listen(0));
	peer.request(1, { kEcho, 1, kGood, "", cbor(Json::object()) });
	const auto frames = peer.wait_frames(1);
	CHECK(frames.size() == 1 && error_code(frames[0]) == kTestErrors.unavailable);
	verifying.open();
	made.server->close();	//検証が終わるのを待つ
	CHECK(!ran.load());
}

TEST(service_reconnect, "サービス間: 切れたら張り直し、送った要求は unknown、送っていない要求は次の接続で送る") {
	ServerFixture server;
	ClientFixture client(server.keys, server.port);
	client.start();
	CHECK(client.call(kEcho).kind == Kind::answered);

	std::promise<ServiceOutcome> lost;
	client.client->call({ kSlow, 1, Json::object(), "", 5000 }, [&](ServiceOutcome outcome) { lost.set_value(std::move(outcome)); });
	CHECK(wait_until([&] { return server.gate.waiting.load() == 1; }));
	server.lt.loop().dispatch_sync([&] { server.server->drop_peer("someone-else"); });
	CHECK_EQ(client.disconnected.load(), 0);
	server.lt.loop().dispatch_sync([&] { server.server->drop_peer("concordia"); });
	const ServiceOutcome outcome = lost.get_future().get();
	CHECK(outcome.kind == Kind::unknown);
	CHECK_EQ(outcome.reason, "connection lost");
	CHECK(client.call(kEcho).kind == Kind::answered);
	CHECK_EQ(client.connected.load(), 2);
	CHECK_EQ(client.disconnected.load(), 1);
}

TEST(service_ping, "サービス間: 静かな接続に ping を送り、答えない相手は切る") {
	const auto fast = [](ServiceLinkOptions& link) {
		link.ping_interval_ms = 50;
		link.pong_timeout_ms = 100;
	};
	ServerFixture server([&](ServiceServerOptions& options) { fast(options.link); });
	ClientFixture client(server.keys, server.port, [&](ServiceClientOptions& options) { fast(options.link); });
	client.start();
	RawPeer silent(server.keys, server.port);
	silent.stop_answering_ping();
	CHECK(silent.wait_closed());
	std::this_thread::sleep_for(std::chrono::milliseconds(300));
	CHECK(client.call(kEcho).kind == Kind::answered);
	CHECK_EQ(client.connected.load(), 1);	//答えている接続は切れない
	CHECK_EQ(client.disconnected.load(), 0);
}

TEST(service_limits, "サービス間: 接続の数と、答えていない要求の数に上限がある") {
	ServerFixture server([](ServiceServerOptions& options) {
		options.max_connections = 1;
		options.max_unanswered = 2;
	});
	RawPeer peer(server.keys, server.port);
	for (std::uint32_t id = 1; id <= 3; ++id) peer.request(id, { kSlow, 1, kGood, "", cbor(Json::object()) });
	const auto frames = peer.wait_frames(1);
	CHECK(frames.size() == 1 && frames[0].request_id == 3 && error_code(frames[0]) == kTestErrors.unavailable);
	RawPeer second(server.keys, server.port);
	CHECK(second.wait_closed());
	server.gate.open();
	CHECK_EQ(peer.wait_frames(2).size(), 2u);
	peer.request(3, { kEcho, 1, kGood, "", cbor(Json::object()) });	//使い終わった番号は使い回せる
	CHECK_EQ(peer.wait_frames(1).size(), 1u);
}

TEST(service_wrong_peer, "サービス間: 名前が違う相手・証明書を断る相手とは、要求を送らずに終わる") {
	ServerFixture server;
	ClientFixture wrong(server.keys, server.port, [](ServiceClientOptions& options) { options.peer = "actio"; });
	wrong.start();
	CHECK(wrong.call(kEcho, Json::object(), "", 300).kind == Kind::unsent);
	CHECK_EQ(wrong.connected.load(), 0);

	ServiceKeys strangers;	//server が知らない鍵
	strangers.server = server.keys.server;
	ClientFixture refused(strangers, server.port);
	refused.start();
	const ServiceOutcome outcome = refused.call(kEcho, Json::object(), "", 500);
	CHECK(outcome.kind == Kind::unsent || outcome.kind == Kind::unknown);	//断られたと分かる前に送ることがある
}

TEST(service_no_credentials, "サービス間: 資格を用意できなければ送らない") {
	ServerFixture server;
	for (const int mode : { 0, 1, 2 }) {
		ClientFixture client(server.keys, server.port, [mode](ServiceClientOptions& options) {
			options.credentials = [mode](const ServiceCredentialRequest&) -> std::optional<ServiceCredentials> {
				if (mode == 0) throw std::runtime_error("no key");
				if (mode == 1) return std::nullopt;
				return ServiceCredentials{ "", "user:km" };
			};
		});
		client.start();
		const ServiceOutcome outcome = client.call(kEcho);
		CHECK(outcome.kind == Kind::unsent);
		CHECK_EQ(outcome.reason, "no credentials");
	}
}

TEST(service_close, "サービス間: 閉じると、待っている要求はすべて終わる。閉じた後の要求は unsent") {
	ServerFixture server;
	ClientFixture client(server.keys, server.port);
	client.start();
	CHECK(client.call(kEcho).kind == Kind::answered);
	std::atomic<int> unknown{ 0 };
	for (int i = 0; i < 3; ++i) {
		client.client->call({ kSlow, 1, Json::object(), "", 5000 }, [&](ServiceOutcome outcome) {
			if (outcome.kind == Kind::unknown) ++unknown;
		});
	}
	CHECK(wait_until([&] { return server.gate.waiting.load() == 3; }));
	client.client->close();
	CHECK_EQ(unknown.load(), 3);
	CHECK(client.call(kEcho).kind == Kind::unsent);
	server.gate.open();
	server.server->close();
	server.server->close();	//重ねて呼んでよい
}

TEST(service_setup_errors, "サービス間: 使えない設定は、理由つきで断る") {
	const ServiceKeys keys;
	LoopThread lt;
	const auto server_problem = [&](const std::function<void(ServiceServerOptions&)>& change) {
		ServiceServerOptions options = server_options(keys);
		change(options);
		return ServiceServer::create(lt.loop(), std::move(options), check_test_credentials).problem;
	};
	CHECK_EQ(server_problem([](ServiceServerOptions&) {}), "");
	CHECK(!server_problem([](ServiceServerOptions& o) { o.tls = nullptr; }).empty());
	CHECK(!server_problem([&](ServiceServerOptions& o) { o.tls = keys.client_tls(); }).empty());
	CHECK(!server_problem([](ServiceServerOptions& o) { o.link.ping_interval_ms = 0; }).empty());
	CHECK(!ServiceServer::create(lt.loop(), server_options(keys), nullptr).problem.empty());
	const auto client_problem = [&](const std::function<void(ServiceClientOptions&)>& change) {
		ServiceClientOptions options = client_options(keys, 1);
		change(options);
		return ServiceClient::create(lt.loop(), std::move(options)).problem;
	};
	CHECK_EQ(client_problem([](ServiceClientOptions&) {}), "");
	CHECK(!client_problem([&](ServiceClientOptions& o) { o.tls = keys.server_tls(); }).empty());
	CHECK(!client_problem([](ServiceClientOptions& o) { o.peer.clear(); }).empty());
	CHECK(!client_problem([](ServiceClientOptions& o) { o.credentials = nullptr; }).empty());

	auto made = ServiceServer::create(lt.loop(), server_options(keys), check_test_credentials);
	const auto handle = [](const ServiceCaller&, const Json&) -> ServiceAnswer { return Json::object(); };
	CHECK(made.server->add(ServiceOperation{ kEcho, 1, false, kTestErrors, handle }));
	CHECK(!made.server->add(ServiceOperation{ kEcho, 2, false, kTestErrors, handle }));
	CHECK(!made.server->add(ServiceOperation{ 0, 1, false, kTestErrors, handle }));
	CHECK(!made.server->add(ServiceOperation{ kSlow, 1, false, {}, handle }));
	CHECK(!made.server->add(ServiceOperation{ kSlow, 1, false, kTestErrors, nullptr }));
}
