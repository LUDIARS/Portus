// Domain: service-connection
#pragma once
//1 つの相手への、張ったままの接続 (AIFormat protocol/service-transport.md)。切れたら間隔を広げながら張り直す
//  要求を自分で出し直さない。応答を受け取れなかった単発の要求は unknown で返し、やり直すかどうかは呼び出し側が決める
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "portus/event_loop.hpp"
#include "portus/log.hpp"
#include "portus/service_types.hpp"
#include "portus/tls_mutual.hpp"

namespace portus {

//要求に付ける資格。値をログに出さない
struct ServiceCredentials {
	std::string service_auth;
	std::string subject_auth;	//利用者のいない要求では空
};
struct ServiceCredentialRequest {
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 0;
	std::string subject;	//ServiceCall::subject のまま
};
//要求ごとに、送る直前に呼ぶ。worker スレッドで同時に呼ばれるので、待ってよい。用意できなければ空 (例外も同じ)
using ServiceCredentialSource = std::function<std::optional<ServiceCredentials>(const ServiceCredentialRequest& request)>;

struct ServiceClientOptions {
	std::string host;
	int port = 0;
	std::shared_ptr<const TlsMutualContext> tls;	//TlsRole::client。必須
	std::string peer;	//相手の名前。verify_peer の答えがこれと違えば切る。必須
	ServiceCredentialSource credentials;	//必須
	ServiceLinkOptions link;
	int connect_timeout_ms = 5000;		//名前解決を除く、TCP の接続まで
	int reconnect_min_ms = 200;
	int reconnect_max_ms = 30000;
	std::size_t max_waiting = 1024;		//答えを待つ要求と、接続を待つ要求の数
	std::size_t credential_threads = 2;
	Logger log;
};

struct ServiceCall {
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 1;
	Json params = Json::object();	//map
	std::string subject;			//利用者を見分ける値。credentials に渡すだけで、送らない
	int timeout_ms = 10000;			//接続を待つ時間も含む
};

struct ServiceOutcome {
	enum class Kind {
		answered,	//data が入る
		refused,	//相手が error で断った。failure が入る
		unsent,		//送っていない。やり直してよい
		unknown,	//送ったが、答えを受け取れなかった。相手で実行されたかもしれない
	};
	Kind kind = Kind::unsent;
	Json data;
	ServiceFailure failure;
	std::string reason;	//unsent と unknown の理由。相手が送った値は入れない
};

//Thread-safety: thread-safe。done と on_state はループスレッドで呼ぶ (中で待たない)
class ServiceClient {
public:
	struct Created {
		std::unique_ptr<ServiceClient> client;	//使えない設定なら空
		std::string problem;
	};
	[[nodiscard]] static Created create(EventLoop& loop, ServiceClientOptions options);
	~ServiceClient();
	ServiceClient(const ServiceClient&) = delete;
	ServiceClient& operator=(const ServiceClient&) = delete;

	//接続を始める。connected は、相手を確かめたら真、切れたら偽で呼ばれる (つながる前の失敗では呼ばない)
	void start(std::function<void(bool connected, const std::string& reason)> on_state = {});
	//待っている要求をすべて終わらせて切る。資格の用意が動いていれば終わるのを待つ。done と on_state の中からは呼ばない
	void close();

	void call(ServiceCall call, std::function<void(ServiceOutcome outcome)> done);
	//答えが来るまで待つ。ループスレッドからは呼ばない (std::logic_error)
	ServiceOutcome call_and_wait(ServiceCall call);

private:
	struct Core;
	explicit ServiceClient(std::shared_ptr<Core> core);
	std::shared_ptr<Core> core_;
};

}
