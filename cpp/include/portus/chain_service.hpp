// Domain: service-connection
#pragma once
//ステートフルプロセスチェーンの操作を、ServiceServer の上で受ける (AIFormat protocol/stateful-process-chain.md)
//  受付・規定時間での応答・push・ReadChain・CancelChain・期限は ChainHost が決める。ここは、要求と接続と時計と保存をつなぐ
//
//使い方: 操作を add し、durable の記録を restore してから、ServiceServer::listen を呼ぶ
//  begin で木に単位を足して始め、作業が進むたびに ChainWork::update で木を進める
//  やめるときは ServiceServer::close が先
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "portus/chain_host.hpp"
#include "portus/service_server.hpp"

namespace portus {

//受け付けたチェーン 1 つを進める手がかり。写してよい。チェーンや ChainService が無くなった後に使ってもよい (何もしない)
//Thread-safety: thread-safe (child_context を除く)
class ChainWork {
public:
	const ChainKey& key() const { return key_; }

	//木を進める。change はループスレッドで 1 回呼び、終わると応答や push を送る。ループスレッドから呼べば、その場で行う
	//  change の中では待たない。同じチェーンの update を重ねて呼ばない。保持の終わったチェーンでは呼ばない
	void update(std::function<void(ChainTree& tree)> change) const;
	//ほかのサービスを呼ぶ単位に渡す ctx。ループスレッドから呼ぶ (update や begin の中など)
	std::optional<ChainContext> child_context(const std::string& unit) const;

	struct Access;	//ChainService の中身
	ChainWork(std::weak_ptr<Access> access, ChainKey key);

private:
	std::weak_ptr<Access> access_;
	ChainKey key_;
};

struct ChainServiceOperation {
	ChainOperation declaration;
	bool needs_subject = false;
	ServiceErrorCodes errors;	//この契約の番号
	std::vector<std::string> waiting_keys;	//契約が ctx の外に置いた、待ち方の項目。同じ要求かどうかの比較から外す

	//params の項目と、呼び出し元の権限を確かめる。断るなら理由。空ならすべて受ける。ループスレッドで呼ぶので待たない
	std::function<std::optional<ServiceFailure>(const ServiceCaller& caller, const Json& params)> check;
	//新しく受け付けた。根はまだ始まっていない。ループスレッドで呼ぶので、時間のかかる処理は別のスレッドで動かす
	//  durable なら、受け付けた記録を保存し終えてから呼ぶ (保存の前に落ちても、二重に実行しない)
	std::function<void(const ChainWork& work, const Json& params)> begin;
	//止めるべき単位 (取消、期限、失効)。止まったら update で confirm_cancelled を呼ぶ。cancellable なら必須
	std::function<void(const ChainWork& work, const std::vector<std::string>& units)> stop;
};

//durable なチェーンの保存先。専用の 1 本のスレッドで、順に呼ぶ
struct ChainStore {
	//書き終えたら真。偽か例外なら、間を置いて、その時の姿で書き直す
	std::function<bool(const ChainRecord& record)> save;
	std::function<void(const ChainKey& key)> forget;	//消してよい
};

struct ChainServiceOptions {
	ChainHostOptions host;	//max_body_bytes は、相手が受け取れるフレームに合わせる
	ChainStore store;		//durable な操作を足すなら save は必須
	int save_retry_ms = 1000;
	Logger log;
};

//Thread-safety: close と revoke_* はどのスレッドから呼んでもよい。ほかは、待ち受けを始める前に呼ぶ
class ChainService {
public:
	struct Created {
		std::unique_ptr<ChainService> chains;	//ReadChain と CancelChain の番号が既に使われていれば空
		std::string problem;
	};
	//server は借用で、close するまで呼び出し側が生かす。on_disconnected と on_drained はこちらが使う
	[[nodiscard]] static Created create(EventLoop& loop, ServiceServer& server, ChainServiceOptions options);
	~ChainService();
	ChainService(const ChainService&) = delete;
	ChainService& operator=(const ChainService&) = delete;

	//足せなければ理由
	[[nodiscard]] std::optional<std::string> add(ChainServiceOperation operation);
	//保存してあった記録を戻す。途中だったチェーンは interrupted で終わる。偽なら使えない記録 (操作が無い、版が違うなど)
	[[nodiscard]] bool restore(const ChainRecord& record);

	void revoke_subject(const std::string& subject);
	void revoke_all_subjects();	//Cernere とのセッションが切れた

	//以後は何も進めず、書いている途中の保存を待つ。begin・stop・update の中からは呼ばない
	void close();

private:
	struct Core;
	explicit ChainService(std::shared_ptr<Core> core);
	std::shared_ptr<Core> core_;
};

}
