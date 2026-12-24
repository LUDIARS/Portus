// Domain: service-connection
#pragma once
//ChainService の中身 (src 内部専用)
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "portus/chain_service.hpp"
#include "portus/thread_pool.hpp"

namespace portus {

//ChainWork が使う口
struct ChainWork::Access {
	virtual ~Access() = default;
	virtual void update(const ChainKey& key, const std::function<void(ChainTree& tree)>& change) = 0;
	virtual std::optional<ChainContext> child_context(const ChainKey& key, const std::string& unit) const = 0;
	virtual EventLoop& event_loop() = 0;
};

//Thread-safety: loop-thread-only (stopping と storing の submit を除く)
struct ChainService::Core : ChainWork::Access, std::enable_shared_from_this<ChainService::Core> {
	struct CancelAnswer {
		std::uint64_t connection = 0;
		std::uint32_t request_id = 0;
		CancelChainReply reply;
	};
	//1 つのチェーンの保存。書くのは一度に 1 つ
	struct Saving {
		bool running = false;
		bool again = false;	//書いている間に、また変わった
		std::vector<CancelAnswer> answers;	//次に書き終えたら送る、取消の答え
		std::vector<CancelAnswer> answers_running;	//今書いている姿に入っている分
	};

	EventLoop& loop;
	ServiceServer& server;
	ChainServiceOptions options;
	ChainHost host;
	std::map<std::uint16_t, std::shared_ptr<const ChainServiceOperation>> operations;
	std::map<ChainKey, std::shared_ptr<const ChainServiceOperation>> running;	//受け付けて、まだ終わっていないチェーン
	std::map<ChainKey, Json> unstarted;	//durable で、受付の保存を待っている要求の params
	std::map<ChainKey, Saving> savings;
	std::uint64_t timer = 0;
	std::int64_t timer_due_ms = 0;
	std::atomic<bool> stopping{ false };
	std::unique_ptr<ThreadPool> storing;	//1 本。同じチェーンの記録が前後しない

	Core(EventLoop& loop, ServiceServer& server, ChainServiceOptions options);

	void update(const ChainKey& key, const std::function<void(ChainTree& tree)>& change) override;
	std::optional<ChainContext> child_context(const ChainKey& key, const std::string& unit) const override;
	EventLoop& event_loop() override { return loop; }

	//chain_service.cpp
	void accept(const std::shared_ptr<const ChainServiceOperation>& operation, ServiceRequest request);
	void read(const ServiceRequest& request);
	void cancel(const ServiceRequest& request);
	void fail(const ServiceRequest& request, ChainError error);
	void begin(const ChainKey& key, const Json& params);
	void drop_finished(const ChainKey& key);
	void shutdown();

	//chain_output.cpp
	void process(ChainHostOutput out);
	void set_writable(std::uint64_t connection, bool writable);
	void tell_stops(const ChainKey& key);
	void arm_timer();
	void on_timer();

	//chain_store.cpp
	void save(const ChainKey& key);
	void on_saved(const ChainKey& key, std::uint64_t seq, bool ok);
	void forget(const ChainKey& key);
	void answer_cancel(const CancelAnswer& answer);
};

std::int64_t chain_now_ms();	//UNIX エポックのミリ秒

}
