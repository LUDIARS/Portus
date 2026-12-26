// Domain: service-access
#pragma once
//認証局 (Cernere) との常時セッション。登録の一覧を受け取り続け、ほかのサービスを呼ぶための token を取る
//  運び方は持たない。1 つの要求を送って答えを待つ関数を受け取り、自分の糸から順に呼ぶ
//  操作と番号の正本は Cernere spec/interface/service-link.md
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "portus/json.hpp"
#include "portus/service_trust.hpp"

namespace portus {

inline constexpr std::uint16_t kServiceLinkVersion = 1;
enum class ServiceLinkOperation : std::uint16_t {
	open_session = 0x0501,
	issue_service_auth = 0x0502,
	wait_register = 0x0503,
};

struct ServiceLinkAnswer {
	std::optional<Json> body;	//成功の応答。失敗と切断は空
	std::string reason;			//空のときの理由。表示用で、資格を入れない
};
//要求を 1 つ送り、wait まで答えを待つ。答えが無ければ body を空にして返す。例外も同じ扱い
using ServiceLinkCall = std::function<ServiceLinkAnswer(ServiceLinkOperation operation, const std::string& service_auth, const Json& params,
	std::chrono::milliseconds wait)>;

struct ServiceSessionOptions {
	std::string client_id;
	std::string client_secret;	//秘匿値。始めるとき (とやり直すとき) だけ送る
	std::string key_sha256;		//自分が接続で示す公開鍵の指紋 (tls_key_sha256)。受け取る資格は、この鍵の接続でだけ使える
	ServiceLinkCall call;
	std::function<void()> changed;							//一覧を差し替えた。張ってある接続を見直す
	std::function<void()> cut;								//セッションが切れた。利用者に結び付くものをすべて捨てる
	std::function<void(const std::string& message)> log;	//資格は渡さない
	std::chrono::milliseconds answer_within{ 15000 };		//これを過ぎても答えが無ければ、切れたとみなす
	std::chrono::milliseconds retry_first{ 1000 };			//開けなかったときに待つ時間。倍にしながら retry_most まで
	std::chrono::milliseconds retry_most{ 30000 };
};

//始めるとセッションを開き、切れたら開き直す。切れている間も、一覧と、期限の内の token はそのまま使える
//寿命: trust と、call が使う物は、このセッションより長く生かす。止めるときは、call がすぐ戻るように、運ぶ側を先に止める
//Thread-safety: thread-safe。options の関数はセッションの糸からだけ呼ぶ (call は token_for を呼んだ糸からも)
class ServiceSession {
public:
	//call・client_id・client_secret・key_sha256 のどれかが空なら std::invalid_argument
	ServiceSession(ServiceTrust& trust, ServiceSessionOptions options);
	~ServiceSession();	//stop と同じ
	ServiceSession(const ServiceSession&) = delete;
	ServiceSession& operator=(const ServiceSession&) = delete;

	void start();	//2 回目以降は何もしない
	void stop();
	bool open() const;

	//service を呼ぶときの serviceAuth。期限の 1 分前までは同じものを返す。新しく取れなければ、期限の内なら前のものを返す
	//  認証局へ取りに行く間は待つ。呼んでよい相手でない・取れないなら空
	std::optional<std::string> token_for(std::string_view service);
	//相手に断られた token を捨てる。次の token_for が取り直す
	void forget_token(std::string_view service);

private:
	using Clock = std::chrono::steady_clock;
	struct Token {
		std::string text;
		Clock::time_point expires;
	};

	void run(const std::stop_token& stop);
	bool begin();
	bool keep();
	void end(const std::string& reason);
	std::optional<Token> issue(const std::string& service);
	ServiceLinkAnswer ask(ServiceLinkOperation operation, const std::string& service_auth, const Json& params) const;
	bool adopt(const Json& body);
	static std::optional<Token> read_token(const Json& body, Clock::time_point asked);

	ServiceTrust& trust_;
	const ServiceSessionOptions options_;
	mutable std::mutex mutex_;
	std::condition_variable_any wake_;
	std::string session_;	//開いている間だけ
	Token own_;				//認証局を呼ぶときの資格
	std::map<std::string, Token, std::less<>> tokens_;
	std::string failure_;	//最後の失敗。同じ理由を繰り返し記録しないため (セッションの糸だけが触る)
	std::jthread thread_;
};

}
