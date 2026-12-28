// Domain: service-access
#pragma once
//認証局 (Cernere) との常時セッション。登録の一覧を受け取り続け、ほかのサービスを呼ぶための token を取る
//  利用者の証明も扱う。呼ぶ側では取り寄せとログアウトの知らせ、受ける側では失効していないことの確かめ
//  運び方は持たない。1 つの要求を送って答えを待つ関数を受け取り、自分の糸から順に呼ぶ
//  操作と番号の正本は Cernere spec/interface/service-link.md
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "portus/json.hpp"
#include "portus/service_trust.hpp"

namespace portus {

inline constexpr std::uint16_t kServiceLinkVersion = 1;
enum class ServiceLinkOperation : std::uint16_t {
	open_session = 0x0501,
	issue_service_auth = 0x0502,
	wait_register = 0x0503,
	issue_subject_auth = 0x0505,
	check_subject = 0x0506,
	wait_subject = 0x0507,
	end_subject = 0x0508,
};

struct ServiceLinkAnswer {
	std::optional<Json> body;	//成功の応答。失敗と切断は空
	std::string reason;			//空のときの理由。表示用で、資格を入れない
	std::uint16_t code = 0;		//認証局が error で断ったときの番号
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
	//セッションが切れた。利用者に結び付くものをすべて捨てる (ChainHost::revoke_all_subjects)
	//  認証局への接続は、閉じなくてもよい。閉じれば、待っている call が戻ってすぐ開き直せる。閉じなければ、register.wait が戻るまで (長くて 10 秒ほど) 開き直せない
	std::function<void()> cut;
	//利用者の証明を受けるなら、下の 2 つを両方渡す。渡さなければ subject_for はいつも断る
	//  subject_revoked は、その利用者のログインが 1 つ失効したとき。続いている仕事を止める (ChainHost::revoke_subject)。続けて 2 回呼ぶことがある
	std::function<void(const std::string& user)> subject_revoked;
	std::function<bool(const std::string& user)> subject_busy;		//その利用者の仕事が残っているか (ChainHost::has_work_for)。残っている間は見張り続ける
	std::function<void(const std::string& message)> log;	//資格は渡さない
	std::chrono::milliseconds answer_within{ 15000 };		//これを過ぎても答えが無ければ、切れたとみなす
	std::chrono::milliseconds retry_first{ 1000 };			//開けなかったときに待つ時間。倍にしながら retry_most まで
	std::chrono::milliseconds retry_most{ 30000 };
};

//利用者が呼ぶ側に持つログイン。どちらも、認証局の code の交換と結び付け (bind) で得た値。秘匿値
struct ServiceLogin {
	std::string project_token;
	std::string session_binding;
};

struct ServiceProof {
	std::optional<std::string> token;	//subjectAuth に入れる。秘匿値
	std::uint16_t refused = 0;			//空のとき、認証局の error の番号 (kSubjectUnauthenticated など)。0 なら、聞けなかった
};
inline constexpr std::uint16_t kSubjectUnauthenticated = 0x0509;	//利用者に入り直してもらう
inline constexpr std::uint16_t kSubjectForbidden = 0x050a;			//操作の登録か、利用者の同意が足りない

class ServiceWatches;	//受ける側の見張り (src/service/watches.hpp)

//始めるとセッションを開き、切れたら開き直す。切れている間も、一覧と、期限の内の token はそのまま使える
//  利用者の証明は別で、切れたらすべて捨てる。切れている間は、取り寄せることも受けることもできない
//寿命: trust と、call が使う物は、このセッションより長く生かす。止めるときは、call がすぐ戻るように、運ぶ側を先に止める
//Thread-safety: thread-safe。options の関数は、錠を持たずに、セッションの糸から呼ぶ (call と cut は、下の関数を呼んだ糸からも)
class ServiceSession {
public:
	//call・client_id・client_secret・key_sha256 のどれかが空か、subject_revoked と subject_busy の片方だけなら std::invalid_argument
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

	//---- 利用者の代わりに呼ぶ側。どれも認証局の答えを待つので、接続の I/O の糸から呼ばない

	//service の操作 actions を委ねた証明。期限の 1 分前までは同じものを返す
	ServiceProof proof_for(const ServiceLogin& login, std::string_view service, std::vector<std::string> actions);
	//相手に断られた証明を捨てる。次の proof_for が取り直し、入り直しが要るかどうかも分かる
	void forget_proofs(std::string_view session_binding);
	//利用者がログアウトしたら必ず呼ぶ。ログインの期限が過ぎていても、始めた仕事が残っていれば呼ぶ。その証明は全部の相手で失効する
	//  answer_within まで送り直し、済まなければセッションを切る。切れば、このサービスが出した証明は全部失効する
	void end_login(const std::string& session_binding);

	//---- 利用者の証明を受ける側

	//serviceAuth と利用者の証明を確かめる。空なら断る。利用者のいない要求に読み替えない
	//  action は頼まれた操作の名前。ReadChain と CancelChain では std::nullopt (始めたときに確かめてある)
	//  初めて見るログインでは認証局の答えを待つので、接続の I/O の糸から呼ばない
	std::optional<ServiceSubject> subject_for(const ServiceCall& call, std::string_view subject_auth, std::optional<std::string_view> action);
	//その利用者の、失効していないログインを見張っているか (ChainHostOptions::subject_valid)。待たない
	bool subject_valid(std::string_view user) const;

private:
	using Clock = std::chrono::steady_clock;
	struct Token {
		std::string text;
		Clock::time_point expires;
	};

	struct Opened {	//要求を出したときのセッション。答えが届いたときに変わっていれば、その答えを使わない
		std::uint64_t number = 0;
		std::string session;
		std::string credential;
	};
	struct Proof {
		std::string binding;
		std::string service;
		std::vector<std::string> actions;	//順に並べたもの
		Token token;
	};

	void run(const std::stop_token& stop);
	bool begin();
	bool keep();
	std::optional<Opened> opened() const;
	bool still_open(const Opened& opened) const { return !session_.empty() && number_ == opened.number; }	//mutex_ の中で呼ぶ
	void close(std::uint64_t number, const std::string& reason);
	void follow(const std::stop_token& stop);
	std::string listen(const std::stop_token& stop, const Opened& opened, std::int64_t& after);
	std::vector<std::int64_t> releases();
	std::optional<Token> issue(const std::string& service);
	ServiceLinkAnswer ask(ServiceLinkOperation operation, const std::string& service_auth, const Json& params, std::optional<std::chrono::milliseconds> within = std::nullopt) const;
	bool adopt(const Json& body);
	static std::optional<Token> read_token(const Json& body, Clock::time_point asked);

	ServiceTrust& trust_;
	const ServiceSessionOptions options_;
	mutable std::mutex mutex_;
	std::condition_variable_any wake_;
	std::string session_;	//開いている間だけ
	std::uint64_t number_ = 0;	//開くたびに増える
	Token own_;				//認証局を呼ぶときの資格
	std::map<std::string, Token, std::less<>> tokens_;
	std::vector<Proof> proofs_;
	std::map<std::string, Clock::time_point, std::less<>> ended_;	//ログアウトした session_binding → 忘れてよい時刻
	const std::unique_ptr<ServiceWatches> watches_;	//証明を受けないなら空
	std::string failure_;	//最後の失敗。同じ理由を繰り返し記録しないため (セッションの糸だけが触る)
	std::jthread thread_;
	std::jthread follower_;	//失効を待ち受ける
};

}
