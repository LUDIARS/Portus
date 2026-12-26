// Domain: service-access
#include "portus/service_session.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "test.hpp"

using namespace portus;
using namespace std::chrono_literals;
using Operation = ServiceLinkOperation;

namespace {

Json one_peer(const char* revision, bool outbound) {
	return Json::object({ { "revision", revision }, { "signingKeys", Json::array() },
		{ "peers", Json::array({ Json::object({ { "service", "beta" }, { "keys", Json::array({ std::string(64, 'b') }) }, { "generation", 1 }, { "inbound", true },
			{ "outbound", outbound }, { "scopes", Json::array() } }) }) } });
}

//認証局の代わり。待つ要求には、answer を入れるか、切るまで答えない
class FakeAuthority {
public:
	ServiceLinkAnswer call(Operation operation, const std::string& auth, const Json& params) {
		std::unique_lock<std::mutex> lock(mutex_);
		if (down_) return { std::nullopt, "no route" };
		if (operation == Operation::open_session) {
			++opened;
			CHECK_EQ(auth, "id:secret");
			CHECK_EQ(params.at("key").as_string(), std::string(64, 'a'));
			if (broken_open) return { Json::object({ { "session", "s" } }), "" };
			return { Json::object({ { "session", "s" + std::to_string(opened) }, { "token", "own" + std::to_string(opened) }, { "expiresInMs", own_lasts.load() }, { "register", one_peer("r1", true) } }), "" };
		}
		CHECK_EQ(params.at("session").as_string(), "s" + std::to_string(opened));
		if (operation == Operation::issue_service_auth) {
			++issued;
			if (refuse_issue) return { std::nullopt, "refused" };
			return { Json::object({ { "token", params.at("audience").as_string() + "-" + std::to_string(issued) }, { "expiresInMs", token_lasts.load() } }), "" };
		}
		last_auth = auth;
		++waits_;
		moved_.notify_all();
		const auto mine = cuts_;
		moved_.wait(lock, [&] { return down_ || cuts_ != mine || !answers_.empty(); });
		if (down_ || cuts_ != mine) return { std::nullopt, "cut" };
		Json next = answers_.front();
		answers_.pop_front();
		return { next, "" };
	}
	void answer(Json next) { change([&] { answers_.push_back(std::move(next)); }); }
	void cut() { change([&] { ++cuts_; }); }
	void set_down(bool down) { change([&] { down_ = down; }); }
	bool waited(int count) {
		std::unique_lock<std::mutex> lock(mutex_);
		return moved_.wait_for(lock, 5s, [&] { return waits_ >= count; });
	}

	std::atomic<int> opened{ 0 }, issued{ 0 }, token_lasts{ 900000 }, own_lasts{ 900000 };
	std::atomic<bool> refuse_issue{ false }, broken_open{ false };
	std::string last_auth;	//waited の後に読む

private:
	template <class F>
	void change(F&& f) {
		std::lock_guard<std::mutex> lock(mutex_);
		f();
		moved_.notify_all();
	}
	std::mutex mutex_;
	std::condition_variable moved_;
	std::deque<Json> answers_;
	bool down_ = false;
	int cuts_ = 0;
	int waits_ = 0;
};

struct Fixture {
	FakeAuthority authority;
	ServiceTrust trust{ "me", ServicePeer{ "authority", { std::string(64, 'c') } } };
	std::atomic<int> changed{ 0 }, cuts{ 0 };
	ServiceSession session{ trust, options() };
	~Fixture() {
		authority.set_down(true);
		session.stop();
	}
	ServiceSessionOptions options() {
		ServiceSessionOptions out;
		out.client_id = "id";
		out.client_secret = "secret";
		out.key_sha256 = std::string(64, 'a');
		out.call = [this](Operation operation, const std::string& auth, const Json& params, std::chrono::milliseconds) { return authority.call(operation, auth, params); };
		out.changed = [this] { ++changed; };
		out.cut = [this] { ++cuts; };
		out.retry_first = 5ms;
		out.retry_most = 20ms;
		return out;
	}
};

}

TEST(service_session_register, "常時セッション: 開くと一覧を受け取り、変わるたびに差し替え、変化が無ければそのまま待つ") {
	Fixture f;
	CHECK(!f.session.open());
	CHECK(!f.session.token_for("beta"));
	f.session.start();
	CHECK(f.authority.waited(1));
	CHECK(f.session.open());
	CHECK_EQ(f.authority.last_auth, "own1");
	CHECK_EQ(f.trust.revision(), "r1");
	f.authority.answer(Json::object());
	CHECK(f.authority.waited(2));
	CHECK_EQ(f.changed.load(), 1);
	f.authority.answer(Json::object({ { "register", one_peer("r2", false) } }));
	CHECK(f.authority.waited(3));
	CHECK_EQ(f.changed.load(), 2);
	CHECK_EQ(f.trust.revision(), "r2");
	CHECK_EQ(f.cuts.load(), 0);
	CHECK_EQ(f.authority.opened.load(), 1);
}

TEST(service_session_cut, "常時セッション: 切れたら知らせて開き直す。切れている間も一覧と期限の内の資格は使える") {
	Fixture f;
	f.session.start();
	CHECK(f.authority.waited(1));
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-1");
	f.authority.set_down(true);
	CHECK(testing::wait_until([&] { return f.cuts == 1 && !f.session.open(); }));
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-1");
	CHECK_EQ(f.trust.service_for_key(std::string(64, 'b')).value_or(""), "beta");
	f.authority.set_down(false);
	CHECK(f.authority.waited(2));
	CHECK(f.session.open());
	CHECK_EQ(f.authority.opened.load(), 2);
	//開き直したら、前の登録で取った資格は使わない
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-2");
	//形の違う一覧も、切れたのと同じ
	f.authority.answer(Json::object({ { "register", Json::object() } }));
	CHECK(f.authority.waited(3));
	CHECK_EQ(f.cuts.load(), 2);
	CHECK_EQ(f.trust.revision(), "r1");
}

TEST(service_session_tokens, "常時セッション: 資格は期限の 1 分前まで使い回し、呼べない相手の分は取りに行かない") {
	Fixture f;
	f.session.start();
	CHECK(f.authority.waited(1));
	CHECK(!f.session.token_for("gamma"));
	CHECK_EQ(f.authority.issued.load(), 0);
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-1");
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-1");
	f.session.forget_token("beta");
	f.authority.token_lasts = 30000;	//残り 1 分を切っているので、次も取り直す
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-2");
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-3");
	f.authority.refuse_issue = true;	//取れなければ、期限の内の間は前のもの
	CHECK_EQ(f.session.token_for("beta").value_or(""), "beta-3");
	f.session.forget_token("beta");
	CHECK(!f.session.token_for("beta"));
}

TEST(service_session_own_credential, "常時セッション: 自分の資格も期限の前に取り直し、取れなければ切れたとみなす") {
	Fixture f;
	f.authority.own_lasts = 30000;
	f.session.start();
	CHECK(f.authority.waited(1));
	CHECK_EQ(f.authority.last_auth, "authority-1");
	f.authority.refuse_issue = true;
	f.authority.token_lasts = 30000;
	f.authority.answer(Json::object());
	CHECK(f.authority.waited(2));	//取り直した分は 15 分もつ
	CHECK_EQ(f.cuts.load(), 0);
	f.authority.cut();
	CHECK(testing::wait_until([&] { return f.cuts >= 2; }));
	f.authority.refuse_issue = false;
	CHECK(f.authority.waited(3));
	CHECK(f.session.open());
}

TEST(service_session_refusal, "常時セッション: 答えの形が違えば開かずにやり直し、設定の漏れと例外でも落ちない") {
	Fixture f;
	f.authority.broken_open = true;
	f.session.start();
	CHECK(testing::wait_until([&] { return f.authority.opened >= 3; }));
	CHECK(!f.session.open());
	CHECK_EQ(f.cuts.load(), 0);
	f.authority.broken_open = false;
	CHECK(f.authority.waited(1));
	CHECK(f.session.open());

	ServiceTrust trust("me");
	CHECK_THROWS(ServiceSession(trust, {}));
	ServiceSessionOptions options = f.options();
	std::atomic<int> tried{ 0 };
	std::vector<std::string> logs;
	std::mutex logs_mutex;
	options.call = [&](Operation, const std::string&, const Json&, std::chrono::milliseconds) -> ServiceLinkAnswer {
		++tried;
		throw std::runtime_error("secret in a message");
	};
	options.log = [&](const std::string& line) {
		std::lock_guard<std::mutex> lock(logs_mutex);
		logs.push_back(line);
	};
	ServiceSession failing(trust, std::move(options));
	failing.start();
	failing.start();
	CHECK(testing::wait_until([&] { return tried >= 3; }));
	failing.stop();
	failing.stop();
	CHECK_EQ(logs.size(), std::size_t{ 1 });
	CHECK_EQ(logs[0], "service session: cannot open: the request failed");
}
