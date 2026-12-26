// Domain: service-access
#include "watches.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace portus {

namespace {

constexpr std::int64_t kProofMs = 5 * 60 * 1000;	//証明の最長の期限
constexpr std::int64_t kSettleMs = 60 * 1000;		//確かめ終えた要求が仕事になるまでの余裕
constexpr std::size_t kMaxReleases = 4096;			//1 回の要求で伝えられる数

}

ServiceWatches::State ServiceWatches::look(const ServiceSubject& subject) {
	if (revoked_.contains(subject.login)) return State::refused;
	const auto found = watches_.find(subject.login);
	if (found == watches_.end()) return State::unknown;
	if (found->second.user != subject.user) return State::refused;
	found->second.proven_until_ms = std::max(found->second.proven_until_ms, subject.expires_at_ms);
	return State::live;
}

bool ServiceWatches::add(const ServiceSubject& subject, std::int64_t number) {
	switch (look(subject)) {
	case State::refused:
		return false;
	case State::live: {
		//同じログインを二つの糸が続けて聞いた。認証局の見張りは、後の番号になっている
		std::int64_t& kept = watches_.find(subject.login)->second.number;
		kept = std::max(kept, number);
		return true;
	}
	case State::unknown:
		break;
	}
	watches_.emplace(subject.login, Watch{ subject.user, number, subject.expires_at_ms });
	++users_[subject.user];
	return true;
}

void ServiceWatches::remove(std::map<std::string, Watch, std::less<>>::iterator at) {
	const auto user = users_.find(at->second.user);
	if (--user->second == 0) users_.erase(user);
	watches_.erase(at);
}

std::vector<std::string> ServiceWatches::revoke(const std::vector<std::string>& logins, std::int64_t now_ms) {
	std::erase_if(revoked_, [&](const auto& entry) { return entry.second <= now_ms; });
	std::vector<std::string> users;
	for (const std::string& login : logins) {
		revoked_.insert_or_assign(login, now_ms + kProofMs + kPasetoMaxFutureSkewMs);
		const auto found = watches_.find(login);
		if (found == watches_.end()) continue;
		if (std::find(users.begin(), users.end(), found->second.user) == users.end()) users.push_back(found->second.user);
		remove(found);
	}
	return users;
}

std::vector<ServiceWatches::Idle> ServiceWatches::idle(std::int64_t now_ms) const {
	std::vector<Idle> out;
	for (const auto& [login, watch] : watches_) {
		if (watch.proven_until_ms + kSettleMs < now_ms) out.push_back({ login, watch.user, watch.proven_until_ms });
	}
	return out;
}

void ServiceWatches::drop(const Idle& idle) {
	const auto found = watches_.find(idle.login);
	if (found == watches_.end() || found->second.proven_until_ms != idle.proven_until_ms) return;
	released_.push_back(found->second.number);
	remove(found);
}

std::vector<std::int64_t> ServiceWatches::take_released() {
	const auto count = static_cast<std::ptrdiff_t>((std::min)(released_.size(), kMaxReleases));
	std::vector<std::int64_t> out(released_.begin(), released_.begin() + count);
	released_.erase(released_.begin(), released_.begin() + count);
	return out;
}

bool ServiceWatches::has_user(std::string_view user) const {
	return users_.find(user) != users_.end();
}

void ServiceWatches::forget() {
	watches_.clear();
	users_.clear();
	released_.clear();
}

}
