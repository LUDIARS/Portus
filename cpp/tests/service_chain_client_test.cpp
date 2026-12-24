// Domain: service-connection
//呼ぶ側のチェーン。本物の server とつなぐものと、決めたとおりに答える server とつなぐもの
#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "portus/chain_relay.hpp"
#include "portus/chain_service.hpp"
#include "portus/service_client.hpp"
#include "service_fixture.hpp"
#include "test.hpp"

using namespace portus;
using namespace testing;

namespace {

constexpr std::uint16_t kScene = 0x7301;
constexpr std::uint16_t kDetail = 0x7302;
using EndKind = ServiceChainEnd::Kind;

UnitSpec unit(std::string name, std::string key = {}, std::string after = {}, bool start = true) {
	UnitSpec spec;
	spec.name = std::move(name);
	spec.key = std::move(key);
	spec.after = std::move(after);
	spec.start = start;
	return spec;
}

ServiceChainCall scene_call(const std::string& chain, const std::string& subject = {}) {
	ServiceChainCall call;
	call.operation = kScene;
	call.params = Json::object({ { "project", "demo" } });
	call.context.chain = chain;
	call.timing = { .wait_ms = 50, .timeout_ms = 60000, .margin_ms = 500 };
	call.subject = subject;
	return call;
}

//追っているチェーン 1 つの記録
struct Watched {
	std::mutex mu;
	std::vector<std::string> names;	//終端になった単位の key (無ければ name) を、届いた順に
	std::set<std::string> seen;
	std::optional<ServiceChainEnd> end;
	ChainState state = ChainState::pending;
	std::map<std::string, ChainUnit> units;
	std::optional<Json> data;
	int ended = 0;

	ServiceChainEvents events() {
		return {
			.advanced = [this](const ChainEnvelope& envelope, const ChainCall&) {
				std::lock_guard<std::mutex> lock(mu);
				for (const ChainUnit& row : envelope.trace) {
					seen.insert(row.unit);
					if (is_terminal(row.status)) names.push_back(row.key.empty() ? row.name : row.key);
				}
			},
			.ended = [this](const ServiceChainEnd& how, const ChainCall& call) {
				std::lock_guard<std::mutex> lock(mu);
				end = how;
				state = call.state();
				units = call.units();
				data = call.data();
				++ended;
			},
		};
	}
	bool wait(int timeout_ms = 5000) {
		return wait_until([this] {
			std::lock_guard<std::mutex> lock(mu);
			return ended > 0;
		}, timeout_ms);
	}
	bool saw(const std::string& unit) {
		std::lock_guard<std::mutex> lock(mu);
		return seen.contains(unit);
	}
	EndKind kind() {
		CHECK(wait());
		std::lock_guard<std::mutex> lock(mu);
		return end ? end->kind : EndKind::unsent;
	}
};

struct Client {
	LoopThread lt;
	std::unique_ptr<ServiceClient> client;

	Client(const ServiceKeys& keys, int port, const std::function<void(ServiceClientOptions&)>& adjust = {}) {
		ServiceClientOptions options = client_options(keys, port);
		if (adjust) adjust(options);
		auto made = ServiceClient::create(lt.loop(), std::move(options));
		if (!made.client) throw std::runtime_error(made.problem);
		client = std::move(made.client);
		client->start();
	}
};

//チェーンの操作を 1 つ持つ、本物の server
struct ChainServer {
	ServiceKeys keys;
	LoopThread lt;
	std::unique_ptr<ServiceServer> server;
	std::unique_ptr<ChainService> chains;
	int port = 0;

	ChainServer(ServiceKeys keys_, ChainServiceOperation operation, ChainStore store = {}) : keys(std::move(keys_)) {
		auto made = ServiceServer::create(lt.loop(), server_options(keys), check_test_credentials);
		if (!made.server) throw std::runtime_error(made.problem);
		server = std::move(made.server);
		ChainServiceOptions options;
		options.host.push_delay_ms = 0;
		options.store = std::move(store);
		auto service = ChainService::create(lt.loop(), *server, std::move(options));
		chains = std::move(service.chains);
		CHECK_EQ(chains->add(std::move(operation)).value_or(""), "");
		port = server->listen(0);
	}
	~ChainServer() {
		server->close();
		chains->close();
	}
	void cut() {
		lt.loop().dispatch_sync([&] { server->drop_peer(keys.client_name); });
	}
};

ChainServiceOperation operation(std::uint16_t number, const char* root, std::function<void(const ChainWork&, const Json&)> begin) {
	ChainServiceOperation out;
	out.declaration = { .operation = number, .contract_version = 1, .root_name = root, .wait_ms = 50, .timeout_ms = 60000, .cancellable = true };
	out.errors = kTestErrors;
	out.begin = std::move(begin);
	out.stop = [](const ChainWork& work, const std::vector<std::string>& units) {
		for (const std::string& name : units) work.update([name](ChainTree& tree) { (void)tree.confirm_cancelled(name, UnitEffect::none, 9); });
	};
	return out;
}

void succeed(ChainTree& tree, const std::string& name) {
	(void)tree.finish(name, 5);
}

//決めたとおりに答える server。封筒と error は、テストが組み立てる
struct ScriptedServer {
	ServiceKeys keys;
	LoopThread lt;
	std::unique_ptr<ServiceServer> server;
	std::atomic<int> starts{ 0 };
	std::atomic<int> reads{ 0 };
	int port = 0;

	using Run = std::function<void(ServiceServer&, const ServiceRequest&, int count)>;
	ScriptedServer(Run start, Run read) {
		auto made = ServiceServer::create(lt.loop(), server_options(keys), check_test_credentials);
		server = std::move(made.server);
		CHECK(server->add(ServiceRoute{ kScene, 1, false, kTestErrors, [this, start](const ServiceRequest& request) { start(*server, request, ++starts); } }));
		CHECK(server->add(ServiceRoute{ kReadChainOperation, 1, false, kTestErrors, [this, read](const ServiceRequest& request) { read(*server, request, ++reads); } }));
		port = server->listen(0);
	}
	~ScriptedServer() { server->close(); }
};

ChainEnvelope envelope(const std::string& chain, ChainState state, std::uint64_t seq) {
	ChainUnit root;
	root.unit = "1";
	root.name = "scene-structure";
	root.seq = seq;
	root.status = state == ChainState::succeeded ? UnitStatus::succeeded : UnitStatus::running;
	ChainEnvelope out{ chain, "1", seq, state, std::nullopt, { root } };
	if (state == ChainState::succeeded) out.data = Json::object();
	return out;
}

void answer(ServiceServer& server, const ServiceRequest& request, const ChainEnvelope& value) {
	server.reply(request.connection, request.request_id, ServiceFrameKind::response, cbor(to_json(value)), value.state != ChainState::pending);
}

ServiceFailure chain_failure(ChainError error) {
	return { static_cast<std::uint16_t>(error), chain_error_retryable(error), to_string(error), Json::array() };
}

const ScriptedServer::Run kSilent = [](ServiceServer&, const ServiceRequest&, int) {};

}

TEST(chain_client_example, "チェーンの呼び出し: 仕様の例を、前から順に、詳細は終わった順に受け取る") {
	ChainServer server({}, operation(kScene, "scene-structure", [](const ChainWork& work, const Json& params) {
		CHECK_EQ(params.at("project").as_string(), "demo");
		work.update([](ChainTree& tree) {
			CHECK(tree.start("1", 1) == ChainChange::ok);
			for (const char* name : { "spec-check", "fragments", "structure", "scene-graph" }) {
				const std::size_t count = tree.unit_count();
				CHECK(tree.add("1", unit(name, "", count == 1 ? "" : "1." + std::to_string(count - 1), count == 1), 1).change == ChainChange::ok);
			}
		});
		for (int i = 1; i <= 3; ++i) {
			work.update([i](ChainTree& tree) {
				succeed(tree, "1." + std::to_string(i));
				for (const std::string& ready : tree.take_ready()) CHECK(tree.start(ready, 2) == ChainChange::ok);
			});
		}
		work.update([](ChainTree& tree) {
			CHECK(tree.set_result("1.4", Json::object({ { "scenes", 5 } })) == ChainChange::ok);
			for (int i = 1; i <= 5; ++i) CHECK(tree.add("1.4", unit("scene-detail", "s" + std::to_string(i)), 3).change == ChainChange::ok);
		});
		for (const int i : { 2, 5, 1, 3, 4 }) work.update([i](ChainTree& tree) { succeed(tree, "1.4." + std::to_string(i)); });
		work.update([](ChainTree& tree) {
			succeed(tree, "1.4");
			CHECK(tree.set_data(Json::object({ { "scenes", 5 } }), 6) == ChainChange::ok);
			succeed(tree, "1");
		});
	}));
	Client client(server.keys, server.port);
	Watched watched;
	client.client->call_chain(scene_call("c-81"), watched.events());
	CHECK(watched.kind() == EndKind::finished);
	CHECK(watched.state == ChainState::succeeded);
	CHECK(watched.data == Json::object({ { "scenes", 5 } }));
	CHECK_EQ(watched.units.size(), 10u);
	CHECK_EQ(watched.ended, 1);
	const auto position = [&](const char* name) { return std::find(watched.names.begin(), watched.names.end(), name) - watched.names.begin(); };
	CHECK(position("s2") < position("s5") && position("s5") < position("s1") && position("s4") < position("scene-graph") && position("scene-graph") < position("scene-structure"));
}

TEST(chain_client_reconnect, "チェーンの呼び出し: 途中で何度切れても、続きを読んで最後まで追う。実行は 1 回だけ") {
	std::atomic<int> begun{ 0 };
	std::optional<ChainWork> current;
	ChainServer server({}, operation(kScene, "scene-structure", [&](const ChainWork& work, const Json&) {
		work.update([](ChainTree& tree) { CHECK(tree.start("1", 1) == ChainChange::ok); });
		current = work;	//テストのスレッドは begun を見てから読む
		++begun;
	}));
	Client client(server.keys, server.port);
	Watched watched;
	client.client->call_chain(scene_call("c-1"), watched.events());
	CHECK(wait_until([&] { return begun.load() == 1; }));
	std::mt19937 random(20261225);
	const int kDetails = 40;
	for (int i = 1; i <= kDetails; ++i) {
		current->update([i](ChainTree& tree) {
			CHECK(tree.add("1", unit("scene-detail", "s" + std::to_string(i)), 2).change == ChainChange::ok);
			CHECK(tree.set_result("1." + std::to_string(i), Json::object({ { "n", i } })) == ChainChange::ok);
			succeed(tree, "1." + std::to_string(i));
		});
		if (random() % 5 == 0) server.cut();
		std::this_thread::sleep_for(std::chrono::milliseconds(random() % 15));
	}
	server.cut();
	current->update([=](ChainTree& tree) {
		CHECK(tree.set_data(Json::object({ { "scenes", kDetails } }), 6) == ChainChange::ok);
		succeed(tree, "1");
	});
	CHECK(watched.kind() == EndKind::finished);
	CHECK_EQ(begun.load(), 1);
	CHECK_EQ(watched.units.size(), static_cast<std::size_t>(kDetails) + 1);
	server.lt.loop().dispatch_sync([&] {
		current->update([&](ChainTree& tree) {
			for (const ChainUnit& row : tree.envelope().trace) CHECK(watched.units.at(row.unit) == row);
		});
	});
}

TEST(chain_client_refused, "チェーンの呼び出し: 断られた・送れなかった・同じ識別を重ねたことを、分けて知らせる") {
	ChainServiceOperation refusing = operation(kScene, "scene-structure", [](const ChainWork&, const Json&) {});
	refusing.check = [](const ServiceCaller&, const Json&) -> std::optional<ServiceFailure> { return ServiceFailure{ 0x7300, false, "forbidden", Json::array() }; };
	ChainServer server({}, std::move(refusing));
	Client client(server.keys, server.port);
	Watched refused;
	client.client->call_chain(scene_call("c-1"), refused.events());
	CHECK(refused.kind() == EndKind::refused);
	CHECK_EQ(refused.end->failure.code, 0x7300);

	Client offline(server.keys, 1);
	Watched timed_out;
	ServiceChainCall brief = scene_call("c-2");
	brief.timing.timeout_ms = 100;
	offline.client->call_chain(brief, timed_out.events());
	CHECK(timed_out.kind() == EndKind::unsent);
	Watched first;
	Watched second;
	offline.client->call_chain(scene_call("c-3"), first.events());
	offline.client->call_chain(scene_call("c-3"), second.events());
	CHECK(second.kind() == EndKind::unsent);
	CHECK_EQ(first.ended, 0);
	offline.client->cancel_chain("c-3", "1", "x-1", "user-stopped");
	CHECK(first.kind() == EndKind::withdrawn);
	Watched invalid;
	offline.client->call_chain(scene_call("bad chain id"), invalid.events());
	CHECK(invalid.kind() == EndKind::unsent);
	Watched closing;
	offline.client->call_chain(scene_call("c-4"), closing.events());
	offline.client->close();
	CHECK(closing.kind() == EndKind::unsent);
}

TEST(chain_client_silent, "チェーンの呼び出し: 答えが来なければ ReadChain で確かめ、答えない相手は期限の後に unknown で終える") {
	ScriptedServer lost(kSilent, [](ServiceServer& server, const ServiceRequest& request, int count) {
		if (count == 1) return server.fail(request.connection, request.request_id, chain_failure(ChainError::unavailable));	//今は確かめられない。また聞く
		answer(server, request, envelope("c-1", ChainState::succeeded, 1));
	});
	Client client(lost.keys, lost.port);
	Watched watched;
	ServiceChainCall call = scene_call("c-1");
	call.timing.margin_ms = 100;
	client.client->call_chain(call, watched.events());
	CHECK(watched.kind() == EndKind::finished);
	CHECK_EQ(lost.reads.load(), 2);

	ScriptedServer silent(kSilent, kSilent);
	Client waiting(silent.keys, silent.port, [](ServiceClientOptions& options) { options.chain_give_up_ms = 200; });
	Watched never;
	call.timing.timeout_ms = 200;
	waiting.client->call_chain(call, never.events());
	CHECK(never.kind() == EndKind::unknown);
	CHECK_EQ(silent.starts.load(), 1);	//出し直さない
}

TEST(chain_client_no_record, "チェーンの呼び出し: 記録が無いと言われたら、durable だけ同じ識別で出し直す") {
	for (const bool durable : { true, false }) {
		ScriptedServer server([](ServiceServer& out, const ServiceRequest& request, int count) {
			if (count > 1) return answer(out, request, envelope("c-1", ChainState::succeeded, 1));
			out.drop_peer(request.caller.service);	//受け付ける前に切れた
		}, [](ServiceServer& out, const ServiceRequest& request, int) { out.fail(request.connection, request.request_id, chain_failure(ChainError::not_found)); });
		Client client(server.keys, server.port);
		Watched watched;
		ServiceChainCall call = scene_call("c-1");
		call.durable = durable;
		client.client->call_chain(call, watched.events());
		CHECK(watched.kind() == (durable ? EndKind::finished : EndKind::unknown));
		CHECK_EQ(server.starts.load(), durable ? 2 : 1);
		if (!durable) CHECK_EQ(watched.end->failure.code, static_cast<std::uint16_t>(ChainError::not_found));
	}
}

TEST(chain_client_broken_peer, "チェーンの呼び出し: 決まりに合わない答えでは、接続を切って unknown で終える。待っていない push は捨てる") {
	const auto end_with = [](const ScriptedServer::Run& start) {
		ScriptedServer server(start, kSilent);
		Client client(server.keys, server.port);
		Watched watched;
		client.client->call_chain(scene_call("c-1"), watched.events());
		return watched.kind();
	};
	CHECK(end_with([](ServiceServer& server, const ServiceRequest& request, int) { answer(server, request, envelope("c-9", ChainState::succeeded, 1)); }) == EndKind::unknown);
	CHECK(end_with([](ServiceServer& server, const ServiceRequest& request, int) {
		answer(server, request, envelope("c-1", ChainState::pending, 2));
		ChainEnvelope rewritten = envelope("c-1", ChainState::succeeded, 3);
		server.reply(request.connection, request.request_id, ServiceFrameKind::push, cbor(to_json(envelope("c-8", ChainState::succeeded, 9))), false);	//違うチェーン。捨てる
		server.reply(request.connection, request.request_id, ServiceFrameKind::push, cbor(to_json(rewritten)), true);
	}) == EndKind::finished);
}

TEST(chain_client_cancel, "チェーンの呼び出し: 取消は、受け付ける前に届いても、切れても、相手に届くまで繰り返す") {
	std::atomic<int> begun{ 0 };
	ChainServer server({}, operation(kScene, "scene-structure", [&](const ChainWork& work, const Json&) {
		work.update([](ChainTree& tree) {
			CHECK(tree.start("1", 1) == ChainChange::ok);
			CHECK(tree.add("1", unit("scene-graph"), 1).change == ChainChange::ok);
		});
		++begun;
	}));
	Client client(server.keys, server.port);
	Watched watched;
	client.client->call_chain(scene_call("c-1", "km"), watched.events());
	CHECK(wait_until([&] { return begun.load() == 1; }));
	server.cut();
	client.client->cancel_chain("c-1", "1", "x-1", "user-stopped");
	CHECK(watched.kind() == EndKind::finished);
	CHECK(watched.state == ChainState::cancelled);
}

TEST(chain_relay_three_services, "チェーンの中継: 三つのサービスをまたいでも番号が重ならず、許していない項目は起点に届かない") {
	ServiceKeys lower_keys;
	lower_keys.server_name = "anatomia";
	lower_keys.client_name = "praeforma";
	std::atomic<int> lower_mode{ 0 };
	auto lower = std::make_unique<ChainServer>(lower_keys, operation(kDetail, "scene-detail", [&](const ChainWork& work, const Json& params) {
		work.update([&](ChainTree& tree) {
			CHECK(tree.start(work.key().call, 1) == ChainChange::ok);
			const auto step = tree.add(work.key().call, unit("analyze"), 1);
			CHECK(step.change == ChainChange::ok);
			if (lower_mode.load() == 1) return;	//止められるまで動き続ける
			CHECK(tree.set_result(step.unit, Json::object({ { "internal", "path" } })) == ChainChange::ok);
			succeed(tree, step.unit);
			CHECK(tree.set_data(Json::object({ { "title", params.at("scene") } }), 2) == ChainChange::ok);
			succeed(tree, work.key().call);
		});
	}));
	Client to_lower(lower->keys, lower->port);
	std::atomic<ServiceClient*> target{ to_lower.client.get() };

	const auto finish_when_done = [](ChainTree& tree) {
		for (const char* name : { "1.1.1", "1.1.2" }) {
			const ChainUnit* row = tree.find(name);
			if (!row || !is_terminal(row->status)) return;
		}
		(void)tree.finish("1.1", 5);
		(void)tree.set_data(Json::object(), 5);
		(void)tree.finish("1", 5);
	};
	ChainServiceOperation middle = operation(kScene, "scene-structure", [&](const ChainWork& work, const Json&) {
		work.update([&](ChainTree& tree) {
			CHECK(tree.start(work.key().call, 1) == ChainChange::ok);
			CHECK(tree.add(work.key().call, unit("scene-graph"), 1).change == ChainChange::ok);
			for (const char* scene : { "s1", "s2" }) {
				UnitSpec spec = unit("scene-detail", scene);
				spec.req = UnitRequest{ "anatomia", "detail", Json::object({ { "scene", scene } }) };
				spec.call_unit_limit = 4;
				const auto added = tree.add("1.1", spec, 1);
				CHECK(added.change == ChainChange::ok);
				ChainRelayCall call;
				call.unit = added.unit;
				call.operation = kDetail;
				call.params = Json::object({ { "scene", scene } });
				call.timing = { .wait_ms = 50, .timeout_ms = 60000 };
				call.filter = [](ChainUnit& row) {
					if (row.name != "scene-detail") keep_chain_outline(row);	//中の単位の結果は見せない
				};
				call.after = finish_when_done;
				CHECK(relay_chain(work, *target.load(), std::move(call)));
			}
		});
	});
	middle.stop = [&](const ChainWork& work, const std::vector<std::string>& units) {
		for (const std::string& name : units) {
			if (name.starts_with("1.1.")) cancel_relay(work, *target.load(), name, "x-1", "parent-stopped");
			else work.update([name](ChainTree& tree) { (void)tree.confirm_cancelled(name, UnitEffect::none, 9); });
		}
	};
	ChainServer upper({}, std::move(middle));
	Client client(upper.keys, upper.port);

	Watched watched;
	client.client->call_chain(scene_call("c-1"), watched.events());
	CHECK(watched.kind() == EndKind::finished);
	CHECK(watched.state == ChainState::succeeded);
	CHECK_EQ(watched.units.size(), 6u);
	CHECK(watched.units.at("1.1.2").result == Json::object({ { "title", "s2" } }));
	CHECK(watched.units.at("1.1.2.1").name == "analyze" && !watched.units.at("1.1.2.1").result);
	CHECK(watched.units.at("1.1.1").res && watched.units.at("1.1.1").res->observed);

	lower_mode = 1;
	Watched cancelled;
	client.client->call_chain(scene_call("c-2"), cancelled.events());
	CHECK(wait_until([&] { return cancelled.saw("1.1.1.1") && cancelled.saw("1.1.2.1"); }));	//三つ目のサービスまで動いている
	client.client->cancel_chain("c-2", "1", "x-1", "user-stopped");
	CHECK(cancelled.kind() == EndKind::finished);
	CHECK(cancelled.state == ChainState::cancelled);
	CHECK(cancelled.units.at("1.1.2.1").status == UnitStatus::cancelled);

	Client offline(lower_keys, 1);	//送る前に取り消す
	target = offline.client.get();
	Watched withdrawn;
	client.client->call_chain(scene_call("c-4"), withdrawn.events());
	CHECK(wait_until([&] { return withdrawn.saw("1.1.2"); }));
	client.client->cancel_chain("c-4", "1", "x-1", "user-stopped");
	CHECK(withdrawn.kind() == EndKind::finished);
	CHECK(withdrawn.state == ChainState::cancelled);
	CHECK(withdrawn.units.at("1.1.1").effect == UnitEffect::none);
	target = to_lower.client.get();

	to_lower.client->close();	//呼べない相手
	Watched unreachable;
	client.client->call_chain(scene_call("c-3"), unreachable.events());
	CHECK(unreachable.kind() == EndKind::finished);
	CHECK(unreachable.state == ChainState::failed);
	CHECK(unreachable.units.at("1.1.1").error && unreachable.units.at("1.1.1").error->kind == "unreachable");
	CHECK(unreachable.units.at("1.1.1").effect == UnitEffect::none);
}
