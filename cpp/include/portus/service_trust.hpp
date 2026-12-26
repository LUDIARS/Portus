// Domain: service-access
#pragma once
//サービスどうしの要求を、認証局 (Cernere) の登録と照らして確かめる。入出力を持たない
//  - 接続の相手: 示した公開鍵の指紋から、登録されたサービスを引く
//  - 要求の資格 (serviceAuth): 認証局が署名し、宛先・呼び出し元・接続の鍵・登録の世代に結び付いた短い token
//  登録の一覧は認証局から受け取って差し替える (portus/service_session.hpp)。一覧に無い相手は、どこからつないでも認めない
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "portus/json.hpp"
#include "portus/paseto.hpp"

namespace portus {

//相手 1 つ。向きは一覧を受け取った側から見たもの
struct ServicePeer {
	std::string service{};
	std::vector<std::string> keys{};		//公開鍵 (SubjectPublicKeyInfo) の SHA-256。小文字 hex。入れ替えの間だけ 2 つになる
	std::int64_t generation = 0;		//登録の世代。上がったら、前の世代の token を認めない
	bool inbound = false;				//相手が自分を呼んでよい
	bool outbound = false;				//自分が相手を呼んでよい
	std::vector<std::string> scopes{};	//相手に認めた権限 (資源:動作)
};

struct ServiceRegister {
	std::string revision{};	//一覧の版。中身が同じなら同じ
	std::vector<PasetoPublicKey> signing_keys{};
	std::vector<ServicePeer> peers{};
};

//認証局の答えを読む。形が違う・同じサービスや鍵が二度出る・多すぎるなら空。知らない key は読み飛ばす
std::optional<ServiceRegister> parse_service_register(const Json& body);

//要求 1 つ分の、確かめる材料
struct ServiceCall {
	std::string_view service_auth;		//秘匿値。ログに出さない
	std::string_view connected_service;	//接続の相手 (TLS で確かめたもの)
	std::string_view connected_key;		//その公開鍵の指紋
};

//Thread-safety: thread-safe
class ServiceTrust {
public:
	//self: 自分のサービスコード
	//authority: 認証局。一覧を受け取る前からつなげる相手で、鍵の指紋は設定で渡す。認証局自身が使うときは空のまま
	explicit ServiceTrust(std::string self, ServicePeer authority = {});

	//一覧を差し替える。自分か認証局と同じ名前・鍵が入っていたら、前の一覧のまま false
	bool replace(ServiceRegister next);

	//その鍵を持つサービス。要求をやりとりする向きが一つも無い相手は、登録されていても認めない
	std::optional<std::string> service_for_key(std::string_view key_sha256) const;

	//要求ごとに呼ぶ。署名、期限、宛先、呼び出し元、接続の鍵、世代、向きのどれか 1 つでも合わなければ false
	bool accepts(const ServiceCall& call, std::optional<std::int64_t> now_ms = std::nullopt) const;

	bool may_call(std::string_view service) const;							//自分がそのサービスを呼んでよいか
	bool has_scope(std::string_view service, std::string_view scope) const;	//そのサービスに、その権限が認められているか
	std::string revision() const;											//今の一覧の版。まだ無ければ空

	const std::string& self() const { return self_; }
	const std::string& authority() const { return authority_.service; }

private:
	struct Known;
	std::shared_ptr<const Known> known() const;

	std::string self_;
	ServicePeer authority_;
	mutable std::mutex mutex_;
	std::shared_ptr<const Known> known_;	//差し替えるだけで中身を変えない。読む側は取り出した版をロックの外で使う
};

}
