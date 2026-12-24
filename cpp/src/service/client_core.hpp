// Domain: service-connection
#pragma once
//ServiceClient の中身 (src 内部専用)
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "dialer.hpp"
#include "link.hpp"
#include "portus/chain_call.hpp"
#include "portus/service_client.hpp"
#include "portus/thread_pool.hpp"

namespace portus {

//Thread-safety: loop-thread-only (stopping と pool の submit を除く)
struct ServiceClient::Core : std::enable_shared_from_this<ServiceClient::Core> {
	enum class Dropped { disconnected, no_credentials };
	//送る要求 1 つ。資格を用意し終えたときに、同じ接続がまだ開いていれば送る
	struct Draft {
		ServiceCredentialRequest who;
		std::string params;	//CBOR
		std::function<std::optional<std::uint32_t>()> take_id;	//送るときに番号を取る。もう送らなくてよいなら空
		std::function<void(Dropped why)> dropped;	//送らなかった
	};
	struct Plain {
		ServiceCall call;
		std::string params;
		std::function<void(ServiceOutcome)> done;
		std::uint64_t timer = 0;
		std::uint32_t request_id = 0;	//送った後の番号
		bool sent = false;
	};

	using ChainId = std::pair<std::string, std::string>;	//chain と call
	struct Chain {
		ServiceChainCall request;
		std::string params;	//ctx を入れた CBOR
		ServiceChainEvents events;
		std::shared_ptr<ChainCall> call;
		std::int64_t give_up_ms = 0;	//ここまで待って分からなければ終える
		std::int64_t sent_ms = 0;
		std::uint64_t timer = 0;
		bool sent = false;		//元の要求を一度は送った
		bool preparing = false;	//要求か ReadChain の資格を用意している
		std::string cancel_id;	//取消を頼まれた。相手に届いたら空に戻す
		std::string cancel_reason;
	};

	EventLoop& loop;
	ServiceClientOptions options;
	std::function<void(bool, const std::string&)> on_state;
	std::shared_ptr<ServiceDialer> dialer;
	std::shared_ptr<ServiceLink> link;	//開いているか、ハンドシェイクの途中
	ChainInbox inbox;	//番号の割り当て
	std::map<std::uint64_t, Plain> calls;
	std::map<std::uint32_t, std::uint64_t> plain_ids;	//番号 → calls。待つのをやめた要求の番号も、答えが来るまで残す
	std::map<ChainId, Chain> chains;
	std::uint64_t next_call = 1;
	std::uint64_t retry_timer = 0;
	int retry_ms = 0;
	bool started = false;
	std::atomic<bool> stopping{ false };
	std::unique_ptr<ThreadPool> pool;	//資格の用意と名前解決

	Core(EventLoop& loop, ServiceClientOptions options);

	bool open() const { return link && link->open(); }

	//client.cpp
	void connect();
	void on_dialed(socket_t fd, const std::string& reason);
	void on_opened();
	void on_closed(bool was_open, const std::string& reason);
	void retry_later(const std::string& reason);
	void shutdown();
	void on_frame(ServiceFrame frame);
	void transmit(Draft draft);
	std::optional<ServiceCredentials> prepare(const ServiceCredentialRequest& who) const;

	//client_plain.cpp
	void start_call(ServiceCall call, std::function<void(ServiceOutcome)> done);
	void send_call(std::uint64_t ticket);
	void finish_call(std::uint64_t ticket, ServiceOutcome outcome);
	void give_up(std::uint64_t ticket, const std::string& reason);
	bool on_plain_answer(const ServiceFrame& frame);	//単発の要求の番号でなければ偽
	void on_plain_disconnected();

	//client_chain.cpp
	void start_chain(ServiceChainCall request, ServiceChainEvents events);
	void resume_chain(const ChainId& id);	//つながっている。まだなら要求を、送ってあれば ReadChain を送る
	void send_chain(const ChainId& id, bool read);
	void end_chain(const ChainId& id, const ServiceChainEnd& end);
	void watch_chain(const ChainId& id);
	void check_chain(const ChainId& id);
	void on_envelope(const ServiceFrame& frame);
	void on_chain_error(const ServiceFrame& frame);
	void on_read_refused(const ChainId& id, const ServiceFailure& failure);
	void cancel_chain(const ChainId& id, const std::string& cancel_id, const std::string& reason);
	void send_cancel(const ChainId& id);
	void retry_cancel(const ChainId& id);
};

}
