// Domain: service-access
#include "portus/service_session.hpp"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>

namespace portus {

namespace {

constexpr std::chrono::minutes kRenewBefore{ 1 };	//期限のこれだけ前から、新しい token を取りに行く
constexpr double kMaxTokenMs = 60.0 * 60 * 1000;

void tell(const std::function<void()>& callback) {
	if (callback) callback();
}

}

ServiceSession::ServiceSession(ServiceTrust& trust, ServiceSessionOptions options) : trust_(trust), options_(std::move(options)) {
	if (!options_.call || options_.client_id.empty() || options_.client_secret.empty() || options_.key_sha256.empty()) {
		throw std::invalid_argument("service session: call, client_id, client_secret and key_sha256 are required");
	}
}

ServiceSession::~ServiceSession() {
	stop();
}

void ServiceSession::start() {
	std::lock_guard<std::mutex> lock(mutex_);
	if (thread_.joinable()) return;
	thread_ = std::jthread([this](const std::stop_token& stop) { run(stop); });
}

void ServiceSession::stop() {
	thread_.request_stop();
	if (thread_.joinable()) thread_.join();
}

bool ServiceSession::open() const {
	std::lock_guard<std::mutex> lock(mutex_);
	return !session_.empty();
}

void ServiceSession::run(const std::stop_token& stop) {
	auto pause = options_.retry_first;
	while (!stop.stop_requested()) {
		if (begin()) {
			bool kept = false;
			while (!stop.stop_requested() && keep()) kept = true;
			//開いてすぐ切れることを繰り返すときは、間隔を延ばし続ける
			if (kept) pause = options_.retry_first;
			end(stop.stop_requested() ? std::string() : failure_);
		}
		std::unique_lock<std::mutex> lock(mutex_);
		wake_.wait_for(lock, stop, pause, [] { return false; });
		pause = std::min(pause * 2, options_.retry_most);
	}
}

//セッションを開き、一覧と、認証局を呼ぶための資格を受け取る
bool ServiceSession::begin() {
	const auto asked = Clock::now();
	const ServiceLinkAnswer answer = ask(ServiceLinkOperation::open_session, options_.client_id + ":" + options_.client_secret,
		Json::object({ { "key", options_.key_sha256 } }));
	std::string reason = answer.reason;
	if (answer.body) {
		auto token = read_token(*answer.body, asked);
		const std::string& session = answer.body->at("session").as_string();
		if (token && !session.empty() && adopt(answer.body->at("register"))) {
			{
				std::lock_guard<std::mutex> lock(mutex_);
				session_ = session;
				own_ = std::move(*token);
				tokens_.clear();
			}
			failure_.clear();
			if (options_.log) options_.log("service session: open");
			return true;
		}
		reason = "the answer is malformed";
	}
	if (options_.log && reason != failure_) options_.log("service session: cannot open: " + reason);
	failure_ = reason;
	return false;
}

//次の変化まで待つ。続けられなければ false (理由は failure_)
bool ServiceSession::keep() {
	if (own_.expires - Clock::now() < kRenewBefore) {
		auto token = issue(trust_.authority());
		if (!token) {
			failure_ = "cannot renew the credential";
			return false;
		}
		std::lock_guard<std::mutex> lock(mutex_);
		own_ = std::move(*token);
	}
	const ServiceLinkAnswer answer = ask(ServiceLinkOperation::wait_register, own_.text, Json::object({ { "session", session_ }, { "revision", trust_.revision() } }));
	if (!answer.body) {
		failure_ = answer.reason;
		return false;
	}
	const Json* next = answer.body->find("register");
	if (next && !adopt(*next)) {
		failure_ = "the register is malformed";
		return false;
	}
	return true;
}

void ServiceSession::end(const std::string& reason) {
	{
		std::lock_guard<std::mutex> lock(mutex_);
		session_.clear();
	}
	if (options_.log && !reason.empty()) options_.log("service session: cut: " + reason);
	tell(options_.cut);
}

bool ServiceSession::adopt(const Json& body) {
	auto next = parse_service_register(body);
	if (!next || !trust_.replace(std::move(*next))) return false;
	tell(options_.changed);
	return true;
}

std::optional<std::string> ServiceSession::token_for(std::string_view service) {
	if (!trust_.may_call(service)) return std::nullopt;
	std::optional<Token> held;
	bool can_ask = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (const auto found = tokens_.find(service); found != tokens_.end()) held = found->second;
		can_ask = !session_.empty();
	}
	const auto left = held ? held->expires - Clock::now() : Clock::duration::zero();
	if (left > kRenewBefore) return held->text;
	if (can_ask) {
		if (auto token = issue(std::string(service))) {
			std::lock_guard<std::mutex> lock(mutex_);
			tokens_.insert_or_assign(std::string(service), *token);
			return token->text;
		}
	}
	if (left > Clock::duration::zero()) return held->text;
	return std::nullopt;
}

void ServiceSession::forget_token(std::string_view service) {
	std::lock_guard<std::mutex> lock(mutex_);
	if (const auto found = tokens_.find(service); found != tokens_.end()) tokens_.erase(found);
}

std::optional<ServiceSession::Token> ServiceSession::issue(const std::string& service) {
	std::string session;
	std::string credential;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		session = session_;
		credential = own_.text;
	}
	const auto asked = Clock::now();
	const ServiceLinkAnswer answer = ask(ServiceLinkOperation::issue_service_auth, credential, Json::object({ { "session", session }, { "audience", service } }));
	if (!answer.body) return std::nullopt;
	return read_token(*answer.body, asked);
}

ServiceLinkAnswer ServiceSession::ask(ServiceLinkOperation operation, const std::string& service_auth, const Json& params) const {
	try {
		return options_.call(operation, service_auth, params, options_.answer_within);
	} catch (const std::exception&) {
		return { std::nullopt, "the request failed" };	//例外の文言には、何が入っているか分からない
	}
}

//時計のずれに左右されないように、期限は残り時間で受け取り、頼んだ時刻から数える
std::optional<ServiceSession::Token> ServiceSession::read_token(const Json& body, Clock::time_point asked) {
	const std::string& text = body.at("token").as_string();
	const double lasts = body.at("expiresInMs").as_number();
	if (text.empty() || text.size() > kPasetoMaxTokenBytes || !(lasts > 0 && lasts <= kMaxTokenMs)) return std::nullopt;
	return Token{ text, asked + std::chrono::milliseconds(static_cast<std::int64_t>(lasts)) };
}

}
