// Domain: service-connection
#pragma once
//受け付けたチェーンの単位から、ほかのサービスのチェーンを呼ぶ
//  相手の行を自分の木へ写し、拒否・届かない・結果が不明、を単位の終わり方に直す
#include <functional>
#include <string>

#include "portus/chain_service.hpp"
#include "portus/service_client.hpp"

namespace portus {

struct ChainRelayCall {
	std::string unit;	//req と call_unit_limit を付けて足し、始めてある単位
	std::uint16_t operation = 0;
	std::uint16_t contract_version = 1;
	Json params = Json::object();
	ChainCallTiming timing;	//相手の宣言
	bool durable = false;	//相手の宣言
	std::string subject;
	ChainTree::RowFilter filter;	//自分の呼び出し元に見せない項目を落とす。必須 (状態だけなら keep_chain_outline)
	//相手の行を写すたびに、同じ update の中で呼ぶ。単位が終わったら、次を始めるか根を終える
	std::function<void(ChainTree& tree)> after;
};

//ループスレッド (ChainWork::update や begin の中など) から呼ぶ。client は、終わるまで生かしておく
//  呼べなければ偽で、単位は変えない (チェーンが終わっている、filter が無い、呼び出しの単位でない)
//  kind は、届かなければ unreachable (副作用なし)、結果が分からなければ interrupted (副作用は不明)
[[nodiscard]] bool relay_chain(const ChainWork& work, ServiceClient& client, ChainRelayCall call);

//ChainServiceOperation::stop で受け取った単位が呼び出しなら、相手にも取消を送る。止まったかどうかは、相手の封筒で分かる
void cancel_relay(const ChainWork& work, ServiceClient& client, const std::string& unit, const std::string& cancel_id, const std::string& reason);

}
