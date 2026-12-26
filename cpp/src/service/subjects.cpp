// Domain: service-access
//利用者の証明。呼ぶ側の取り寄せとログアウトの知らせ、受ける側の照会と失効の待ち受け
#include <algorithm>
#include <cmath>
#include <utility>

#include "portus/service_session.hpp"
#include "portus/util.hpp"
#include "watches.hpp"

namespace portus {

namespace {

constexpr std::chrono::minutes kRenewBefore{ 1 };
constexpr std::chrono::minutes kRememberEnded{ 20 };		//ログイン (15 分) より長く覚えておけば、認証局が断る
constexpr std::chrono::milliseconds kFirstRetry{ 200 };
constexpr std::chrono::milliseconds kMostRetry{ 2000 };
constexpr std::chrono::seconds kInFlight{ 1 };			//確かめ終えた要求が、仕事として始まるまで
constexpr std::uint16_t kSessionClosed = 0x0505;
constexpr double kMaxInteger = 9007199254740991.0;	//2^53 - 1

std::optional<std::int64_t> whole(const Json& value) {
	const double number = value.as_number(-1);
	if (!value.is_number() || !(number >= 0 && number <= kMaxInteger) || std::trunc(number) != number) return std::nullopt;
	return static_cast<std::int64_t>(number);
}

Json list_of(const std::vector<std::string>& values) {
	Json out = Json::array();
	for (const std::string& value : values) out.push_back(value);
	return out;
}

}

//---- 呼ぶ側

ServiceProof ServiceSession::proof_for(const ServiceLogin& login, std::string_view service, std::vector<std::string> actions) {
	if (login.session_binding.empty() || !trust_.may_call(service)) return {};
	std::sort(actions.begin(), actions.end());
	actions.erase(std::unique(actions.begin(), actions.end()), actions.end());
	const auto now = opened();
	if (!now) return {};
	const auto same = [&](const Proof& proof) { return proof.binding == login.session_binding && proof.service == service && proof.actions == actions; };
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (ended_.contains(login.session_binding)) return { std::nullopt, kSubjectUnauthenticated };
		const auto held = std::find_if(proofs_.begin(), proofs_.end(), same);
		if (held != proofs_.end() && held->token.expires - Clock::now() > kRenewBefore) return { held->token.text };
	}
	const auto asked = Clock::now();
	const ServiceLinkAnswer answer = ask(ServiceLinkOperation::issue_subject_auth, now->credential,
		Json::object({ { "session", now->session }, { "audience", std::string(service) }, { "projectToken", login.project_token },
			{ "sessionBinding", login.session_binding }, { "actions", list_of(actions) } }));
	if (!answer.body) return { std::nullopt, answer.code };
	auto token = read_token(*answer.body, asked);
	if (!token) return {};
	std::lock_guard<std::mutex> lock(mutex_);
	//頼んでいる間にログアウトしたか、セッションが切れた。どちらも、この証明は使えない
	if (ended_.contains(login.session_binding)) return { std::nullopt, kSubjectUnauthenticated };
	if (!still_open(*now)) return {};
	std::erase_if(proofs_, [&](const Proof& proof) { return same(proof) || proof.token.expires <= asked; });
	proofs_.push_back({ login.session_binding, std::string(service), std::move(actions), *token });
	return { std::move(token->text) };
}

void ServiceSession::forget_proofs(std::string_view session_binding) {
	std::lock_guard<std::mutex> lock(mutex_);
	std::erase_if(proofs_, [&](const Proof& proof) { return proof.binding == session_binding; });
}

void ServiceSession::end_login(const std::string& session_binding) {
	if (session_binding.empty()) return;
	const auto began = Clock::now();
	forget_proofs(session_binding);
	{
		std::lock_guard<std::mutex> lock(mutex_);
		std::erase_if(ended_, [&](const auto& entry) { return entry.second <= began; });
		ended_.insert_or_assign(session_binding, began + kRememberEnded);
	}
	const auto now = opened();
	if (!now) return;	//切れていれば、出した証明は全部失効している
	const auto give_up = began + options_.answer_within;
	auto pause = kFirstRetry;
	for (;;) {
		const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(give_up - Clock::now());
		if (left <= std::chrono::milliseconds::zero()) break;
		//自分の資格は途中で替わることがある
		const auto current = opened();
		if (!current || current->number != now->number) return;
		const ServiceLinkAnswer answer = ask(ServiceLinkOperation::end_subject, current->credential,
			Json::object({ { "session", now->session }, { "sessionBinding", session_binding } }), left);
		if (answer.body) return;
		if (answer.code == kSessionClosed) break;
		std::unique_lock<std::mutex> lock(mutex_);
		wake_.wait_until(lock, (std::min)(Clock::now() + pause, give_up), [&] { return !still_open(*now); });
		pause = (std::min)(pause * 2, kMostRetry);
	}
	close(now->number, "a logout could not be told");
}

//---- 受ける側

std::optional<ServiceSubject> ServiceSession::subject_for(const ServiceCall& call, std::string_view subject_auth, std::optional<std::string_view> action) {
	if (!watches_ || !trust_.accepts(call)) return std::nullopt;
	auto subject = trust_.read_subject(call, subject_auth);
	if (!subject || (action && !subject->allows(*action))) return std::nullopt;
	const auto now = opened();
	if (!now) return std::nullopt;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!still_open(*now)) return std::nullopt;
		const auto state = watches_->look(*subject);
		if (state == ServiceWatches::State::live) return subject;
		if (state == ServiceWatches::State::refused) return std::nullopt;
	}
	const ServiceLinkAnswer answer = ask(ServiceLinkOperation::check_subject, now->credential, Json::object({ { "session", now->session }, { "token", std::string(subject_auth) } }));
	if (!answer.body || !answer.body->at("valid").as_bool()) return std::nullopt;
	const auto number = whole(answer.body->at("watch"));
	if (!number) return std::nullopt;
	std::lock_guard<std::mutex> lock(mutex_);
	if (!still_open(*now) || !watches_->add(*subject, *number)) return std::nullopt;
	return subject;
}

bool ServiceSession::subject_valid(std::string_view user) const {
	std::lock_guard<std::mutex> lock(mutex_);
	return !session_.empty() && watches_ && watches_->has_user(user);
}

//開いている間、失効を聞き続ける。続けられなければ、セッションごと切る
void ServiceSession::follow(const std::stop_token& stop) {
	std::uint64_t followed = 0;
	while (!stop.stop_requested()) {
		{
			std::unique_lock<std::mutex> lock(mutex_);
			if (!wake_.wait(lock, stop, [&] { return !session_.empty() && number_ != followed; })) return;
			followed = number_;
		}
		std::int64_t after = 0;
		std::string reason;
		while (!stop.stop_requested() && reason.empty()) {
			const auto now = opened();
			if (!now || now->number != followed) break;
			reason = listen(stop, *now, after);
		}
		if (!reason.empty() && !stop.stop_requested()) close(followed, reason);
	}
}

//失効を 1 回聞く。続けられなければ、その理由
std::string ServiceSession::listen(const std::stop_token& stop, const Opened& opened, std::int64_t& after) {
	Json params = Json::object({ { "session", opened.session }, { "after", after } });
	if (const auto numbers = releases(); !numbers.empty()) {
		Json list = Json::array();
		for (const std::int64_t number : numbers) list.push_back(number);
		params.set("release", std::move(list));
	}
	const ServiceLinkAnswer answer = ask(ServiceLinkOperation::wait_subject, opened.credential, params);
	if (!answer.body) return answer.reason.empty() ? "no answer about revocations" : answer.reason;
	const auto seq = whole(answer.body->at("seq"));
	const Json& revoked = answer.body->at("revoked");
	if (!seq || !revoked.is_array() || *seq - after != static_cast<std::int64_t>(revoked.items().size())) return "the revocations are out of step";
	std::vector<std::string> logins;
	for (const Json& login : revoked.items()) {
		if (login.as_string().empty()) return "the revocations are malformed";
		logins.push_back(login.as_string());
	}
	std::vector<std::string> users;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!still_open(opened)) return {};
		users = watches_->revoke(logins, now_ms());
	}
	//先に受付を止めてから、続いている仕事を止める
	for (const std::string& user : users) options_.subject_revoked(user);
	after = *seq;
	//失効の直前に確かめ終えた要求は、今止めた後に仕事を始めることがある。ほかのログインが生きている利用者は
	//subject_valid では止まらないので、少し待ってもう一度止める
	{
		std::unique_lock<std::mutex> lock(mutex_);
		std::erase_if(users, [&](const std::string& user) { return !watches_->has_user(user); });
		if (users.empty()) return {};
		wake_.wait_for(lock, stop, kInFlight, [&] { return !still_open(opened); });
		if (!still_open(opened)) return {};
	}
	for (const std::string& user : users) options_.subject_revoked(user);
	return {};
}

std::vector<std::int64_t> ServiceSession::releases() {
	std::vector<ServiceWatches::Idle> idle;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		idle = watches_->idle(now_ms());
	}
	std::erase_if(idle, [&](const ServiceWatches::Idle& login) { return options_.subject_busy(login.user); });
	std::lock_guard<std::mutex> lock(mutex_);
	for (const ServiceWatches::Idle& login : idle) watches_->drop(login);
	return watches_->take_released();
}

}
