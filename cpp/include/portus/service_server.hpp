// Domain: service-connection
#pragma once
//サービス間の要求を受ける口 (AIFormat protocol/service-transport.md)
//  1 つの要求を次の順に見て、最初に当たった理由だけを返す。資格が通るまで params を CBOR として読まない
//    フレーム → 操作 → 版 → 資格 (要求ごと) → CBOR → 操作の処理
//  待ち受けは相互認証の TLS だけ。平文で待ち受ける設定は無い
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

#include "portus/event_loop.hpp"
#include "portus/log.hpp"
#include "portus/service_types.hpp"
#include "portus/tls_mutual.hpp"

namespace portus {

//要求に付いてきた、まだ確かめていない資格。検証の中でだけ有効。値をログに出さない
struct ServiceCredentialsView {
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 0;
	std::string_view peer;				//TLS で確かめた接続の相手
	std::string_view peer_key_sha256;	//その公開鍵の指紋
	std::string_view service_auth;		//空のものは、検証を呼ばずに断る
	std::string_view subject_auth;		//利用者のいない要求では空
};

//確かめた呼び出し元
struct ServiceCaller {
	std::string service;	//接続の相手と同じでなければ断る
	std::string subject;	//利用者。いなければ空
	bool operator==(const ServiceCaller&) const = default;
};

enum class ServiceAuthRefusal {
	invalid,		//検証できない、失効している
	unavailable,	//今は確かめられない (Cernere に届かないなど)
};
using ServiceAuthResult = std::variant<ServiceCaller, ServiceAuthRefusal>;
//worker スレッドで呼ぶので、待ってよい。同時に呼ばれる。例外は unavailable として扱う
using ServiceAuthenticator = std::function<ServiceAuthResult(const ServiceCredentialsView& credentials)>;

//要求を断るときに返す、その契約の番号。3 つとも必須
struct ServiceErrorCodes {
	std::uint16_t version_unsupported = 0;
	std::uint16_t unauthenticated = 0;
	std::uint16_t unavailable = 0;	//混雑、時間切れ、処理の例外。retryable を付けて返す
};

//資格と params の形を確かめ終えた要求
struct ServiceRequest {
	std::uint64_t connection = 0;	//使い回さない番号
	std::uint32_t request_id = 0;
	ServiceCaller caller;
	Json params;	//map
};

//要求を受けた後の扱いを、自分で持つ操作 (チェーンの操作など)。run はループスレッドで呼び、待たずに戻る
//  答えは ServiceServer::reply で返す。答えるまで、同じ番号の要求は来ない
struct ServiceRoute {
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 1;
	bool needs_subject = false;	//利用者の証明が無い要求を断る
	ServiceErrorCodes errors;
	std::function<void(ServiceRequest request)> run;
};

//単発の操作。handle は worker スレッドで呼ぶので、待ってよい。例外は unavailable で答える
using ServiceAnswer = std::variant<Json, ServiceFailure>;	//成功なら map
struct ServiceOperation {
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 1;
	bool needs_subject = false;
	ServiceErrorCodes errors;
	std::function<ServiceAnswer(const ServiceCaller& caller, const Json& params)> handle;
};

struct ServiceServerOptions {
	std::shared_ptr<const TlsMutualContext> tls;	//TlsRole::server。必須
	ServiceLinkOptions link;
	std::size_t max_connections = 64;
	std::size_t max_unanswered = 256;	//1 接続の、まだ答えていない要求の数 (pending で答えたものは数えない)
	std::size_t max_unanswered_bytes = 64 * 1024 * 1024;	//全接続の、まだ答えていない要求の body の合計
	std::size_t auth_threads = 2;
	int auth_timeout_ms = 2000;			//超えたら unavailable。後から通っても実行しない
	std::size_t worker_threads = 4;		//単発の操作を動かす
	Logger log;
};

//Thread-safety: close と reply はどのスレッドから呼んでもよい。ほかは、待ち受けを始める前か、ループスレッドから呼ぶ
class ServiceServer {
public:
	struct Created {
		std::unique_ptr<ServiceServer> server;	//使えない設定なら空
		std::string problem;
	};
	[[nodiscard]] static Created create(EventLoop& loop, ServiceServerOptions options, ServiceAuthenticator authenticate);
	~ServiceServer();
	ServiceServer(const ServiceServer&) = delete;
	ServiceServer& operator=(const ServiceServer&) = delete;

	//操作を足す。同じ番号が既にある、0 番、error の番号が無い、関数が空なら偽
	[[nodiscard]] bool add(ServiceRoute route);
	[[nodiscard]] bool add(ServiceOperation operation);

	//待ち受けた port を返す。待ち受けられなければ std::runtime_error (port が使用中など)
	int listen(int port, const std::string& host = "127.0.0.1");
	//待ち受けをやめて全接続を切り、動いている検証と操作が終わるのを待つ。操作の中からは呼ばない
	void close();

	//要求に答える。last なら、この番号を使い終わる (pending の封筒を送るときだけ偽)
	//  kind は response・push・error。接続が切れた・番号を使い終わった後なら、何もしない
	void reply(std::uint64_t connection, std::uint32_t request_id, ServiceFrameKind kind, std::string body, bool last = true);
	void fail(std::uint64_t connection, std::uint32_t request_id, const ServiceFailure& failure);
	//送るものを残さずに番号だけを使い終わる (続きの届け先が、同じ接続の別の番号へ移った)
	void release(std::uint64_t connection, std::uint32_t request_id);

	bool congested(std::uint64_t connection) const;	//送信待ちが high_water を超えている
	std::string_view peer(std::uint64_t connection) const;	//接続の相手。切れていれば空
	void drop_peer(std::string_view service);	//その相手の接続をすべて切る (鍵を失効させたとき)

	//接続の変化。ループスレッドで呼ぶ
	void on_disconnected(std::function<void(std::uint64_t connection)> notify);
	void on_drained(std::function<void(std::uint64_t connection)> notify);	//送信待ちがはけた

private:
	struct Core;
	explicit ServiceServer(std::shared_ptr<Core> core);
	std::shared_ptr<Core> core_;
};

}
