// Domain: service-access
#pragma once
//利用者の証明を受ける側の控え。見張っているログインと、失効したログイン
//  Thread-safety: not thread-safe。ServiceSession が 1 つの mutex で守る。時刻は UNIX エポックのミリ秒を引数で受ける
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "portus/service_trust.hpp"

namespace portus {

class ServiceWatches {
public:
	enum class State {
		unknown,	//見張っていない。認証局に聞く
		live,
		refused,
	};
	struct Idle {	//証明の期限が過ぎたログイン。利用者の仕事が残っていなければ、見張りをやめる
		std::string login;
		std::string user;
		std::int64_t proven_until_ms = 0;
	};

	//証明が届いた。見張っていれば、最後に見た証明の期限を延ばす
	State look(const ServiceSubject& subject);
	//認証局が有効と答えた。答えより先に失効が届いていれば false
	bool add(const ServiceSubject& subject, std::int64_t number);
	//失効が届いた。仕事を止める利用者を返す
	std::vector<std::string> revoke(const std::vector<std::string>& logins, std::int64_t now_ms);

	std::vector<Idle> idle(std::int64_t now_ms) const;
	//その間に新しい証明が届いていなければ、見張りをやめる
	void drop(const Idle& idle);
	std::vector<std::int64_t> take_released();

	bool has_user(std::string_view user) const;
	//セッションが切れた。見張りと番号は認証局の側でも無くなっている。失効したことは忘れない
	void forget();

private:
	struct Watch {
		std::string user;
		std::int64_t number = 0;
		std::int64_t proven_until_ms = 0;
	};
	std::map<std::string, Watch, std::less<>> watches_;	//login → 見張り
	std::map<std::string, std::size_t, std::less<>> users_;	//利用者 → 見張っているログインの数
	std::map<std::string, std::int64_t, std::less<>> revoked_;	//login → 忘れてよい時刻
	std::vector<std::int64_t> released_;

	void remove(std::map<std::string, Watch, std::less<>>::iterator at);
};

}
