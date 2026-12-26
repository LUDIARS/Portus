// Domain: service-access
//利用者の証明。呼ぶ側の取り寄せとログアウト、受ける側の確かめと失効
#include "portus/service_session.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "../src/service/watches.hpp"
#include "paseto_sign.hpp"
#include "portus/crypto.hpp"
#include "portus/util.hpp"
#include "test.hpp"

using namespace portus;
using namespace std::chrono_literals;
using Operation = ServiceLinkOperation;

namespace {

const std::string kMyKey(64, 'a');
const std::string kCallerKey(64, 'b');
//paseto-standard/test-vectors の v4.json の鍵 (公開されている試験用)
const char* const kSeed = "b4cbfb43df4ce210727d953e4a713307fa19bb7d9f85041438d9e11b942a3774";
const char* const kPublic = "1eb9dbbbbc047c03fd70604e0071f0987e16b28b757225c11f00415d0e20b1a2";

std::string from_hex(const std::string& text) {
	std::string out;
	CHECK(hex_decode(text, out));
	return out;
}

Json register_body() {
	const auto peer = [](const char* service, const std::string& key, bool inbound) {
		return Json::object({ { "service", service }, { "keys", Json::array({ key }) }, { "generation", 3 }, { "inbound", inbound }, { "outbound", !inbound }, { "scopes", Json::array() } });
	};
	return Json::object({ { "revision", "r1" }, { "signingKeys", Json::array({ Json::object({ { "kid", "v1" }, { "publicKey", base64_encode(from_hex(kPublic)) } }) }) },
		{ "peers", Json::array({ peer("caller", kCallerKey, true), peer("callee", std::string(64, 'e'), false) }) } });
}

std::string sign(const Json& claims) { return testing::sign_v4_public(from_hex(kSeed), claims.dump()); }

std::string service_auth() {
	return sign(Json::object({ { "kind", "service" }, { "sub", "caller" }, { "aud", "me" }, { "cnf", Json::object({ { "spki", kCallerKey } }) }, { "gen", 3 },
		{ "iat", iso_time(now_ms() - 1000) }, { "exp", iso_time(now_ms() + 600000) } }));
}

Json proof_claims(const std::string& user, const std::string& login, std::int64_t lasts_ms = 300000) {
	return Json::object({ { "kind", "user_for_service" }, { "sub", user }, { "aud", "me" }, { "act", "caller" }, { "actions", Json::array({ "Read", "Write" }) }, { "login", login },
		{ "cnf", Json::object({ { "spki", kCallerKey } }) }, { "gen", 3 }, { "iat", iso_time(now_ms() - 1000) }, { "exp", iso_time(now_ms() + lasts_ms) } });
}
std::string proof(const std::string& user, const std::string& login, std::int64_t lasts_ms = 300000) { return sign(proof_claims(user, login, lasts_ms)); }

//認証局の代わり。待つ要求には、revoke するか、切るまで答えない
class FakeAuthority {
public:
	using Handler = std::function<ServiceLinkAnswer(const Json& params)>;

	ServiceLinkAnswer call(Operation operation, const Json& params) {
		std::unique_lock<std::mutex> lock(mutex_);
		++counts_[operation];
		moved_.notify_all();
		if (down_) return { std::nullopt, "no route" };
		if (operation == Operation::open_session) {
			++session_;
			last_ = 0;
			moved_.notify_all();
			return { Json::object({ { "session", "s" + std::to_string(session_) }, { "token", "own" }, { "expiresInMs", 900000 }, { "register", register_body() } }), "" };
		}
		const int mine = session_;
		if (cut_ >= mine || params.at("session").as_string() != "s" + std::to_string(mine)) return { std::nullopt, "closed", 0x0505 };
		if (const auto handler = handlers_.find(operation); handler != handlers_.end()) {
			const Handler run = handler->second;
			lock.unlock();
			return run(params);
		}
		if (operation == Operation::issue_subject_auth) return { Json::object({ { "token", "proof-" + std::to_string(counts_[operation]) }, { "expiresInMs", 300000 } }), "" };
		if (operation == Operation::check_subject) return { Json::object({ { "valid", true }, { "watch", ++last_watch_ } }), "" };
		if (operation == Operation::end_subject) return { Json::object(), "" };
		if (operation == Operation::wait_subject) {
			after_ = static_cast<std::int64_t>(params.at("after").as_number(-1));
			CHECK_EQ(after_, last_);
			for (const Json& number : params.at("release").items()) released_.push_back(static_cast<std::int64_t>(number.as_number()));
			moved_.notify_all();
			moved_.wait_for(lock, 20ms, [&] { return down_ || cut_ >= mine || !revoked_.empty(); });
			if (down_ || cut_ >= mine) return { std::nullopt, "cut" };
			Json logins = Json::array();
			for (const std::string& login : revoked_) logins.push_back(login);
			last_ += static_cast<std::int64_t>(revoked_.size()) + skew_;
			revoked_.clear();
			return { Json::object({ { "seq", last_ }, { "revoked", std::move(logins) } }), "" };
		}
		moved_.wait(lock, [&] { return down_ || cut_ >= mine; });
		return { std::nullopt, "cut" };
	}
	void on(Operation operation, Handler handler) {
		change([&] { handlers_[operation] = std::move(handler); });
	}
	void revoke(const std::string& login) { change([&] { revoked_.push_back(login); }); }
	void skew(int by) { change([&] { skew_ = by; }); }
	void cut() { change([&] { cut_ = session_; }); }
	void set_down(bool down) { change([&] { down_ = down; }); }
	int count(Operation operation) {
		std::lock_guard<std::mutex> lock(mutex_);
		return counts_[operation];
	}
	bool counted(Operation operation, int least) {
		std::unique_lock<std::mutex> lock(mutex_);
		return moved_.wait_for(lock, 5s, [&] { return counts_[operation] >= least; });
	}
	std::vector<std::int64_t> released() {
		std::lock_guard<std::mutex> lock(mutex_);
		return released_;
	}

private:
	template <class F>
	void change(F&& f) {
		std::lock_guard<std::mutex> lock(mutex_);
		f();
		moved_.notify_all();
	}
	std::mutex mutex_;
	std::condition_variable moved_;
	std::map<Operation, Handler> handlers_;
	std::map<Operation, int> counts_;
	std::vector<std::string> revoked_;
	std::vector<std::int64_t> released_;
	std::int64_t last_ = 0, after_ = 0, last_watch_ = 0;
	int session_ = 0, cut_ = 0, skew_ = 0;
	bool down_ = false;
};

//要求を途中で止めておく
class Gate {
public:
	void pass() {
		std::unique_lock<std::mutex> lock(mutex_);
		arrived_ = true;
		moved_.notify_all();
		moved_.wait_for(lock, 5s, [&] { return open_; });
	}
	bool arrived() {
		std::unique_lock<std::mutex> lock(mutex_);
		return moved_.wait_for(lock, 5s, [&] { return arrived_; });
	}
	void open() {
		std::lock_guard<std::mutex> lock(mutex_);
		open_ = true;
		moved_.notify_all();
	}

private:
	std::mutex mutex_;
	std::condition_variable moved_;
	bool arrived_ = false, open_ = false;
};

struct Fixture {
	FakeAuthority authority;
	ServiceTrust trust{ "me", ServicePeer{ "authority", { std::string(64, 'c') } } };
	std::atomic<int> cuts{ 0 };
	std::atomic<bool> busy{ false };
	std::mutex users_mutex;
	std::vector<std::string> stopped;	//仕事を止めた利用者
	ServiceSession session;

	explicit Fixture(std::chrono::milliseconds answer_within = 5s) : session(trust, options(answer_within)) {
		session.start();
		CHECK(testing::wait_until([&] { return session.open(); }));
	}
	~Fixture() {
		authority.set_down(true);
		session.stop();
	}
	ServiceSessionOptions options(std::chrono::milliseconds answer_within) {
		ServiceSessionOptions out;
		out.client_id = "id";
		out.client_secret = "secret";
		out.key_sha256 = kMyKey;
		out.call = [this](Operation operation, const std::string&, const Json& params, std::chrono::milliseconds) { return authority.call(operation, params); };
		out.cut = [this] {
			authority.cut();	//接続を切る。待っている要求が戻る
			++cuts;
		};
		out.subject_revoked = [this](const std::string& user) {
			std::lock_guard<std::mutex> lock(users_mutex);
			stopped.push_back(user);
		};
		out.subject_busy = [this](const std::string&) { return busy.load(); };
		out.answer_within = answer_within;
		out.retry_first = 5ms;
		out.retry_most = 20ms;
		return out;
	}
	std::string user_of(const std::string& token, std::optional<std::string_view> action = "Read") {
		const auto subject = session.subject_for({ service_auth(), "caller", kCallerKey }, token, action);
		return subject ? subject->user : "";
	}
	std::size_t stops() {
		std::lock_guard<std::mutex> lock(users_mutex);
		return stopped.size();
	}
};

const ServiceLogin kLogin{ "project-token", "binding" };

}

TEST(service_subject_claims, "利用者の証明: 種類・宛先・呼んだサービス・鍵・世代・期限・操作が全部合うものだけを受ける") {
	Fixture f;
	CHECK_EQ(f.user_of(proof("u1", "l1")), "u1");
	CHECK_EQ(f.user_of(proof("u1", "l1"), "Delete"), "");
	CHECK_EQ(f.user_of(proof("u1", "l1"), std::nullopt), "u1");	//続きを読むときと止めるときは、操作を見ない
	const auto refused_with = [&](const char* claim, Json value) {
		Json claims = proof_claims("u1", "l1");
		claims.set(claim, std::move(value));
		return f.user_of(sign(claims)).empty();
	};
	CHECK(refused_with("kind", "service"));
	CHECK(refused_with("kind", "user_for_project"));
	CHECK(refused_with("aud", "callee"));
	CHECK(refused_with("act", "callee"));
	CHECK(refused_with("act", nullptr));
	CHECK(refused_with("cnf", Json::object({ { "spki", kMyKey } })));
	CHECK(refused_with("gen", 2));
	CHECK(refused_with("sub", ""));
	CHECK(refused_with("login", ""));
	CHECK(refused_with("login", std::string(257, 'l')));
	CHECK(refused_with("exp", iso_time(now_ms() - 1)));
	CHECK(refused_with("iat", iso_time(now_ms() + 60000)));
	CHECK(refused_with("actions", "Read"));
	CHECK(refused_with("actions", Json::array()));
	CHECK(refused_with("actions", Json::array({ "Read", 1 })));
	CHECK_EQ(f.user_of(service_auth()), "");
	CHECK_EQ(f.user_of(""), "");
	//サービスの資格が合わなければ、証明が正しくても受けない
	CHECK(!f.session.subject_for({ proof("u1", "l1"), "caller", kCallerKey }, proof("u1", "l1"), "Read"));
	CHECK_EQ(f.authority.count(Operation::check_subject), 1);
}

TEST(service_subject_check, "利用者の証明: 初めてのログインだけを認証局に聞き、有効でなければ受けない") {
	Fixture f;
	CHECK(!f.session.subject_valid("u1"));
	CHECK_EQ(f.user_of(proof("u1", "l1")), "u1");
	CHECK(f.session.subject_valid("u1"));
	CHECK_EQ(f.user_of(proof("u1", "l1")), "u1");
	CHECK_EQ(f.authority.count(Operation::check_subject), 1);
	CHECK_EQ(f.user_of(proof("u2", "l1")), "");	//同じログインが、別の利用者のものになることは無い
	CHECK_EQ(f.user_of(proof("u1", "l2")), "u1");
	CHECK_EQ(f.authority.count(Operation::check_subject), 2);

	const auto answers = [&](Json body) {
		f.authority.on(Operation::check_subject, [body](const Json&) { return ServiceLinkAnswer{ body, "" }; });
		return f.user_of(proof("u3", "l3"));
	};
	CHECK_EQ(answers(Json::object({ { "valid", false } })), "");
	CHECK_EQ(answers(Json::object({ { "valid", true } })), "");
	CHECK_EQ(answers(Json::object({ { "valid", true }, { "watch", 1.5 } })), "");
	CHECK_EQ(answers(Json::object({ { "watch", 7 } })), "");
	f.authority.on(Operation::check_subject, [](const Json&) -> ServiceLinkAnswer { throw std::runtime_error("no route"); });
	CHECK_EQ(f.user_of(proof("u3", "l3")), "");
	CHECK(!f.session.subject_valid("u3"));
	CHECK_EQ(f.cuts.load(), 0);
}

TEST(service_subject_revoked, "利用者の証明: 失効が届いたら仕事を止め、そのログインの期限の内の証明も受けない") {
	Fixture f;
	CHECK_EQ(f.user_of(proof("u1", "l1")), "u1");
	CHECK_EQ(f.user_of(proof("u1", "l2")), "u1");
	f.authority.revoke("l1");
	CHECK(testing::wait_until([&] { return f.stops() == 2; }));	//ほかのログインが生きているので、すれ違った仕事のためにもう一度止める
	CHECK_EQ(f.stopped[0], "u1");
	CHECK_EQ(f.user_of(proof("u1", "l1")), "");
	CHECK_EQ(f.user_of(proof("u1", "l2")), "u1");
	CHECK(f.session.subject_valid("u1"));
	f.authority.revoke("l2");
	f.authority.revoke("unknown");
	CHECK(testing::wait_until([&] { return f.stops() == 3; }));
	CHECK(!f.session.subject_valid("u1"));
	CHECK_EQ(f.authority.count(Operation::check_subject), 2);
	CHECK_EQ(f.cuts.load(), 0);
}

TEST(service_subject_revoked_first, "利用者の証明: 照会の答えより先に失効が届いたら、有効という答えでも受けない") {
	Fixture f;
	Gate gate;
	f.authority.on(Operation::check_subject, [&](const Json&) {
		gate.pass();
		return ServiceLinkAnswer{ Json::object({ { "valid", true }, { "watch", 1 } }), "" };
	});
	std::string user = "none";
	std::thread asking([&] { user = f.user_of(proof("u1", "l1")); });
	CHECK(gate.arrived());
	const int waits = f.authority.count(Operation::wait_subject);
	f.authority.revoke("l1");
	CHECK(f.authority.counted(Operation::wait_subject, waits + 2));	//失効を受け取り、次を聞きに来た
	gate.open();
	asking.join();
	CHECK_EQ(user, "");
	CHECK(!f.session.subject_valid("u1"));
}

TEST(service_subject_cut, "利用者の証明: 切れたら見張りを全部捨て、前のセッションの答えは使わず、開き直した後に聞き直す") {
	Fixture f;
	CHECK_EQ(f.user_of(proof("u1", "l1")), "u1");
	f.authority.revoke("gone");
	Gate gate;
	f.authority.on(Operation::check_subject, [&](const Json&) {
		gate.pass();
		return ServiceLinkAnswer{ Json::object({ { "valid", true }, { "watch", 9 } }), "" };
	});
	std::string user = "none";
	std::thread asking([&] { user = f.user_of(proof("u2", "l2")); });
	CHECK(gate.arrived());
	f.authority.cut();
	CHECK(testing::wait_until([&] { return f.cuts == 1 && f.session.open(); }));
	CHECK(!f.session.subject_valid("u1"));
	gate.open();
	asking.join();
	CHECK_EQ(user, "");
	CHECK_EQ(f.user_of(proof("u1", "l1")), "u1");
	CHECK_EQ(f.user_of(proof("u3", "gone")), "");	//失効したことは、切れても忘れない
	f.authority.set_down(true);
	CHECK(testing::wait_until([&] { return !f.session.open(); }));
	CHECK_EQ(f.user_of(proof("u1", "l1")), "");
}

TEST(service_subject_out_of_step, "利用者の証明: 失効の番号が合わないか、失効を聞けなければ、セッションを切る") {
	Fixture f;
	CHECK_EQ(f.user_of(proof("u1", "l1")), "u1");
	f.authority.skew(1);
	CHECK(testing::wait_until([&] { return f.cuts >= 1; }));
	f.authority.skew(0);
	CHECK(testing::wait_until([&] { return f.session.open(); }));
	CHECK(!f.session.subject_valid("u1"));
	const int before = f.cuts;
	f.authority.on(Operation::wait_subject, [](const Json&) { return ServiceLinkAnswer{ std::nullopt, "no answer" }; });
	CHECK(testing::wait_until([&] { return f.cuts > before; }));
	f.authority.on(Operation::wait_subject, [](const Json&) { return ServiceLinkAnswer{ Json::object({ { "seq", 1 }, { "revoked", Json::array({ 1 }) } }), "" }; });
	const int again = f.cuts;
	CHECK(testing::wait_until([&] { return f.cuts > again + 2; }));
}

TEST(service_subject_reuse, "利用者の証明: 呼ぶ側は、同じログイン・相手・操作の証明を使い回し、捨てたら取り直す") {
	Fixture f;
	const auto get = [&](const ServiceLogin& login, std::vector<std::string> actions) { return f.session.proof_for(login, "callee", std::move(actions)).token.value_or(""); };
	const std::string first = get(kLogin, { "Read", "Write" });
	CHECK(!first.empty());
	CHECK_EQ(get(kLogin, { "Write", "Read", "Write" }), first);
	CHECK(get(kLogin, { "Read" }) != first);
	CHECK(get({ "project-token", "other" }, { "Read", "Write" }) != first);
	CHECK_EQ(f.authority.count(Operation::issue_subject_auth), 3);
	CHECK(!f.session.proof_for(kLogin, "caller", { "Read" }).token);	//呼んでよい相手ではない
	CHECK_EQ(f.authority.count(Operation::issue_subject_auth), 3);
	f.session.forget_proofs("binding");
	CHECK(get(kLogin, { "Read", "Write" }) != first);

	f.session.forget_proofs("binding");
	f.authority.on(Operation::issue_subject_auth, [](const Json& params) {
		CHECK_EQ(params.at("audience").as_string(), "callee");
		CHECK_EQ(params.at("projectToken").as_string(), "project-token");
		CHECK_EQ(params.at("sessionBinding").as_string(), "binding");
		CHECK_EQ(params.at("actions").items().size(), std::size_t{ 1 });
		return ServiceLinkAnswer{ std::nullopt, "refused", kSubjectUnauthenticated };
	});
	const auto refused = f.session.proof_for(kLogin, "callee", { "Read" });
	CHECK(!refused.token);
	CHECK_EQ(refused.refused, kSubjectUnauthenticated);
	int asked = 0;
	f.authority.on(Operation::issue_subject_auth, [&](const Json&) { return ServiceLinkAnswer{ Json::object({ { "token", "short-" + std::to_string(++asked) }, { "expiresInMs", 30000 } }), "" }; });
	CHECK_EQ(get(kLogin, { "Read" }), "short-1");
	CHECK_EQ(get(kLogin, { "Read" }), "short-2");	//残り 1 分を切っているので、使い回さない
}

TEST(service_subject_logout, "利用者の証明: ログアウトしたら認証局へ知らせ、取り寄せの途中のものも渡さない") {
	Fixture f;
	CHECK(f.session.proof_for(kLogin, "callee", { "Read" }).token);
	Gate gate;
	f.authority.on(Operation::issue_subject_auth, [&](const Json&) {
		gate.pass();
		return ServiceLinkAnswer{ Json::object({ { "token", "late" }, { "expiresInMs", 300000 } }), "" };
	});
	ServiceProof late;
	std::thread asking([&] { late = f.session.proof_for(kLogin, "callee", { "Write" }); });
	CHECK(gate.arrived());
	f.session.end_login("binding");
	CHECK_EQ(f.authority.count(Operation::end_subject), 1);
	gate.open();
	asking.join();
	CHECK(!late.token);
	CHECK_EQ(late.refused, kSubjectUnauthenticated);
	CHECK(!f.session.proof_for(kLogin, "callee", { "Read" }).token);
	CHECK_EQ(f.session.proof_for({ "project-token", "other" }, "callee", { "Read" }).token.value_or(""), "late");
	CHECK_EQ(f.cuts.load(), 0);
}

TEST(service_subject_logout_retry, "利用者の証明: ログアウトの知らせは送り直し、済まなければセッションを切る") {
	Fixture f(600ms);
	std::atomic<int> tries{ 0 };
	f.authority.on(Operation::end_subject, [&](const Json& params) {
		CHECK_EQ(params.at("sessionBinding").as_string(), "binding");
		return ++tries < 2 ? ServiceLinkAnswer{ std::nullopt, "no answer" } : ServiceLinkAnswer{ Json::object(), "" };
	});
	f.session.end_login("binding");
	CHECK_EQ(tries.load(), 2);
	CHECK_EQ(f.cuts.load(), 0);

	CHECK(f.session.proof_for({ "project-token", "other" }, "callee", { "Read" }).token);
	f.authority.on(Operation::end_subject, [](const Json&) { return ServiceLinkAnswer{ std::nullopt, "no answer" }; });
	f.session.end_login("binding");
	CHECK_EQ(f.cuts.load(), 1);
	//切れたら、ほかのログインの証明も残さない
	const int before = f.authority.count(Operation::issue_subject_auth);
	CHECK(testing::wait_until([&] { return f.session.open(); }));
	CHECK(f.session.proof_for({ "project-token", "other" }, "callee", { "Read" }).token);
	CHECK_EQ(f.authority.count(Operation::issue_subject_auth), before + 1);
}

TEST(service_subject_options, "利用者の証明: 受ける側の設定が無ければ断り、片方だけの設定は始める前に断る") {
	ServiceTrust trust("me");
	ServiceSessionOptions options;
	options.client_id = "id";
	options.client_secret = "secret";
	options.key_sha256 = kMyKey;
	options.call = [](Operation, const std::string&, const Json&, std::chrono::milliseconds) { return ServiceLinkAnswer{}; };
	ServiceSession plain(trust, options);
	CHECK(!plain.subject_for({ service_auth(), "caller", kCallerKey }, proof("u1", "l1"), "Read"));
	CHECK(!plain.proof_for(kLogin, "callee", { "Read" }).token);
	plain.end_login("binding");	//開いていなければ、知らせることも無い
	options.subject_busy = [](const std::string&) { return false; };
	CHECK_THROWS(ServiceSession(trust, options));
}

TEST(service_watches_release, "利用者の証明: 期限が過ぎて使っていないログインだけ見張りをやめ、聞き直した分は新しい番号で残す") {
	constexpr std::int64_t kMinute = 60000;
	using State = ServiceWatches::State;
	ServiceWatches watches;
	const ServiceSubject first{ "u1", "l1", { "Read" }, 5 * kMinute };
	CHECK(watches.look(first) == State::unknown);
	CHECK(watches.add(first, 1));
	CHECK(watches.look(first) == State::live);
	CHECK(watches.idle(6 * kMinute).empty());
	const auto idle = watches.idle(6 * kMinute + 1);
	CHECK_EQ(idle.size(), std::size_t{ 1 });
	//調べている間に新しい証明が届いた
	const ServiceSubject later{ "u1", "l1", { "Read" }, 9 * kMinute };
	CHECK(watches.look(later) == State::live);
	watches.drop(idle.at(0));
	CHECK(watches.has_user("u1"));
	CHECK(watches.take_released().empty());
	//二つの糸が続けて聞いた。前の番号が後から届いても、新しいほうを残す
	CHECK(watches.add(later, 4));
	CHECK(watches.add(later, 3));
	watches.drop(watches.idle(10 * kMinute + 1).at(0));
	CHECK(!watches.has_user("u1"));
	CHECK(watches.take_released() == std::vector<std::int64_t>{ 4 });
	CHECK(watches.take_released().empty());
	CHECK(watches.look(later) == State::unknown);
}

TEST(service_watches_revoke, "利用者の証明: 失効したログインは、証明の最長の期限が過ぎるまで覚え、切れても忘れない") {
	constexpr std::int64_t kRemember = 310000;	//5 分と、時計のずれの 10 秒
	ServiceWatches watches;
	const ServiceSubject one{ "u1", "l1", { "Read" }, 1000 }, two{ "u1", "l2", { "Read" }, 1000 }, other{ "u2", "l3", { "Read" }, 1000 };
	CHECK(watches.add(one, 1) && watches.add(two, 2) && watches.add(other, 3));
	CHECK(watches.revoke({ "l1", "l2", "l9" }, 0) == std::vector<std::string>{ "u1" });
	CHECK(!watches.has_user("u1") && watches.has_user("u2"));
	CHECK(!watches.add(one, 4));
	watches.forget();
	CHECK(!watches.has_user("u2"));
	CHECK(watches.revoke({}, kRemember - 1).empty());
	CHECK(watches.look(one) == ServiceWatches::State::refused);
	CHECK(watches.revoke({}, kRemember).empty());
	CHECK(watches.look(one) == ServiceWatches::State::unknown);
}
