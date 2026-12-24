// Domain: service-connection
#include "portus/chain_service.hpp"

#include <algorithm>
#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "service_fixture.hpp"
#include "test.hpp"

using namespace portus;
using namespace testing;

namespace {

constexpr std::uint16_t kScene = 0x7301;
constexpr const char* kGood = "service:concordia";
constexpr const char* kUser = "user:km";

//届いた封筒を、受け手と同じ検査で読む
ChainEnvelope envelope_of(const ServiceFrame& frame) {
	const auto parsed = parse_chain_envelope(from_cbor(frame.body));
	CHECK_EQ(parsed.problem, "");
	return parsed.value.value_or(ChainEnvelope{});
}

std::uint16_t error_code(const ServiceFrame& frame) {
	const auto error = decode_service_error(frame.body);
	return frame.kind == ServiceFrameKind::error && error ? error->code : std::uint16_t{ 0 };
}
constexpr std::uint16_t code(ChainError error) { return static_cast<std::uint16_t>(error); }

UnitSpec unit(std::string name, std::string key = {}) {
	UnitSpec spec;
	spec.name = std::move(name);
	spec.key = std::move(key);
	spec.start = true;
	return spec;
}

//操作の動きを、テストが手で進める server
struct ChainFixture {
	ServiceKeys keys;
	LoopThread lt;
	std::mutex mu;
	std::vector<ChainWork> begun;
	std::vector<std::string> stopped;
	std::vector<ChainRecord> saved;
	std::atomic<bool> store_works{ true };
	std::atomic<int> saves{ 0 };
	std::unique_ptr<ServiceServer> server;
	std::unique_ptr<ChainService> chains;
	int port = 0;

	explicit ChainFixture(const std::function<void(ChainServiceOperation&, ChainServiceOptions&, ServiceServerOptions&)>& adjust = {}, const std::vector<ChainRecord>& records = {}) {
		ServiceServerOptions options = server_options(keys);
		ChainServiceOptions chain_options;
		chain_options.host.push_delay_ms = 0;
		chain_options.save_retry_ms = 30;
		chain_options.store.save = [this](const ChainRecord& record) {
			++saves;
			if (!store_works.load()) throw std::runtime_error("disk full");
			std::lock_guard<std::mutex> lock(mu);
			saved.push_back(record);
			return true;
		};
		ChainServiceOperation operation;
		operation.declaration = { .operation = kScene, .contract_version = 1, .root_name = "scene-structure", .wait_ms = 50, .timeout_ms = 60000, .cancellable = true };
		operation.errors = kTestErrors;
		operation.waiting_keys = { "waitMs" };
		operation.check = [](const ServiceCaller&, const Json& params) -> std::optional<ServiceFailure> {
			if (params.find("forbidden")) return ServiceFailure{ 0x7300, false, "forbidden", Json::array() };
			return std::nullopt;
		};
		operation.begin = [this](const ChainWork& work, const Json&) {
			std::lock_guard<std::mutex> lock(mu);
			begun.push_back(work);
		};
		operation.stop = [this](const ChainWork&, const std::vector<std::string>& units) {
			std::lock_guard<std::mutex> lock(mu);
			stopped.insert(stopped.end(), units.begin(), units.end());
		};
		if (adjust) adjust(operation, chain_options, options);
		auto made = ServiceServer::create(lt.loop(), std::move(options), check_test_credentials);
		if (!made.server) throw std::runtime_error(made.problem);
		server = std::move(made.server);
		auto service = ChainService::create(lt.loop(), *server, std::move(chain_options));
		if (!service.chains) throw std::runtime_error(service.problem);
		chains = std::move(service.chains);
		CHECK_EQ(chains->add(std::move(operation)).value_or(""), "");
		for (const ChainRecord& record : records) CHECK(chains->restore(record));
		port = server->listen(0);
	}
	~ChainFixture() {
		server->close();
		chains->close();
	}

	ChainWork wait_begun(std::size_t count = 1) {
		CHECK(wait_until([&] {
			std::lock_guard<std::mutex> lock(mu);
			return begun.size() >= count;
		}));
		std::lock_guard<std::mutex> lock(mu);
		return begun.at(count - 1);
	}
	std::vector<std::string> wait_stopped() {
		CHECK(wait_until([&] {
			std::lock_guard<std::mutex> lock(mu);
			return !stopped.empty();
		}));
		std::lock_guard<std::mutex> lock(mu);
		return stopped;
	}
};

Json scene_params(const std::string& chain, std::vector<Json::Member> extra = {}) {
	Json out = Json::object({ { "ctx", Json::object({ { "chain", chain }, { "call", "1" }, { "unitLimit", 256 } }) }, { "project", "demo" } });
	for (auto& [key, value] : extra) out.set(key, value);
	return out;
}

void ask(RawPeer& peer, std::uint32_t id, std::uint16_t operation, const Json& params, const char* subject = "") {
	peer.request(id, { operation, 1, kGood, subject, cbor(params) });
}

void ask_read(RawPeer& peer, std::uint32_t id, const std::string& chain, int after_seq, const char* subject = "") {
	ask(peer, id, kReadChainOperation, Json::object({ { "chain", chain }, { "call", "1" }, { "afterSeq", after_seq } }), subject);
}

void ask_cancel(RawPeer& peer, std::uint32_t id, const std::string& chain) {
	ask(peer, id, kCancelChainOperation, Json::object({ { "chain", chain }, { "call", "1" }, { "cancelId", "x-1" }, { "reason", "user-stopped" } }));
}

//1 つだけ届くはずのフレーム
ServiceFrame one(RawPeer& peer) {
	auto frames = peer.wait_frames(1);
	CHECK_EQ(frames.size(), 1u);
	return frames.empty() ? ServiceFrame{} : frames.front();
}

//根を始めて、単位を 1 つ足す
void start_with(const ChainWork& work, const std::string& name) {
	work.update([name](ChainTree& tree) {
		const std::int64_t now = 1000;
		CHECK(tree.start("1", now) == ChainChange::ok);
		CHECK(tree.add("1", unit(name), now).change == ChainChange::ok);
	});
}

void finish_all(const ChainWork& work, const std::string& child) {
	work.update([child](ChainTree& tree) {
		const std::int64_t now = 2000;
		CHECK(tree.set_result(child, Json::object({ { "n", 1 } })) == ChainChange::ok);
		CHECK(tree.finish(child, now) == ChainChange::ok);
		CHECK(tree.set_data(Json::object({ { "scenes", 5 } }), now) == ChainChange::ok);
		CHECK(tree.finish("1", now) == ChainChange::ok);
	});
}

}

TEST(chain_service_quick, "チェーンの受付: 規定時間内に終われば、終端の封筒を 1 回だけ返す") {
	ChainFixture f([](ChainServiceOperation& operation, ChainServiceOptions&, ServiceServerOptions&) { operation.declaration.wait_ms = 5000; });
	RawPeer peer(f.keys, f.port);
	ask(peer, 7, kScene, scene_params("c-1"));
	const ChainWork work = f.wait_begun();
	start_with(work, "spec-check");
	finish_all(work, "1.1");
	const ServiceFrame frame = one(peer);
	CHECK(frame.kind == ServiceFrameKind::response && frame.request_id == 7);
	const ChainEnvelope envelope = envelope_of(frame);
	CHECK(envelope.state == ChainState::succeeded && envelope.data == Json::object({ { "scenes", 5 } }));
	CHECK_EQ(envelope.trace.size(), 2u);
	CHECK(peer.wait_frames(1, 200).empty());
	ask(peer, 7, kScene, scene_params("c-2"));	//番号は使い終わっている
	f.wait_begun(2);
}

TEST(chain_service_pending, "チェーンの受付: 規定時間を過ぎたら pending で答え、変わった単位だけを push し、終端で番号を放す") {
	ChainFixture f;
	RawPeer peer(f.keys, f.port);
	ask(peer, 12, kScene, scene_params("c-81"));
	const ChainWork work = f.wait_begun();
	start_with(work, "scene-graph");
	const ServiceFrame first = one(peer);
	CHECK(first.kind == ServiceFrameKind::response && first.request_id == 12);
	const ChainEnvelope pending = envelope_of(first);
	CHECK(pending.state == ChainState::pending && pending.trace.size() == 2);

	//並列の詳細 5 つを、逆の順に終える
	work.update([](ChainTree& tree) {
		CHECK(tree.set_result("1.1", Json::object({ { "count", 5 } })) == ChainChange::ok);
		for (int i = 1; i <= 5; ++i) CHECK(tree.add("1.1", unit("scene-detail", "s" + std::to_string(i)), 1).change == ChainChange::ok);
	});
	const ServiceFrame graph = one(peer);
	CHECK(graph.kind == ServiceFrameKind::push && graph.request_id == 12);
	CHECK_EQ(envelope_of(graph).trace.size(), 6u);	//根は変わっていないので入らない
	std::vector<std::string> order;
	for (int i = 5; i >= 1; --i) {
		work.update([i](ChainTree& tree) { CHECK(tree.finish("1.1." + std::to_string(i), 2) == ChainChange::ok); });
		const ChainEnvelope detail = envelope_of(one(peer));
		CHECK_EQ(detail.trace.size(), 1u);
		order.push_back(detail.trace.empty() ? "" : detail.trace[0].key);
	}
	CHECK(order == (std::vector<std::string>{ "s5", "s4", "s3", "s2", "s1" }));
	work.update([](ChainTree& tree) {
		CHECK(tree.finish("1.1", 3) == ChainChange::ok);
		CHECK(tree.set_data(Json::object({ { "scenes", 5 } }), 3) == ChainChange::ok);
		CHECK(tree.finish("1", 3) == ChainChange::ok);
	});
	const ServiceFrame last = one(peer);
	CHECK(last.kind == ServiceFrameKind::push && envelope_of(last).state == ChainState::succeeded);
	ask(peer, 12, kScene, scene_params("c-82"));
	f.wait_begun(2);
}

TEST(chain_service_id_in_use, "チェーンの受付: 続きを待っている番号を別の要求で使うと、接続を切る。仕事は止めない") {
	ChainFixture f;
	RawPeer peer(f.keys, f.port);
	ask(peer, 1, kScene, scene_params("c-1"));
	const ChainWork work = f.wait_begun();
	start_with(work, "spec-check");
	one(peer);
	ask(peer, 1, kScene, scene_params("c-2"));
	CHECK(peer.wait_closed());
	finish_all(work, "1.1");
	RawPeer again(f.keys, f.port);
	ask_read(again, 1, "c-1", 0);
	CHECK(envelope_of(one(again)).state == ChainState::succeeded);
}

TEST(chain_service_reconnect, "チェーンの受付: 切れた後の ReadChain に欠けた行を返し、以後は新しい接続にだけ push する") {
	ChainFixture f;
	auto peer = std::make_unique<RawPeer>(f.keys, f.port);
	RawPeer other(f.keys, f.port);
	ask(*peer, 1, kScene, scene_params("c-1"));
	const ChainWork work = f.wait_begun();
	start_with(work, "spec-check");
	const ChainEnvelope before = envelope_of(one(*peer));
	//つながったまま届け先を移す
	ask_read(other, 9, "c-1", static_cast<int>(before.seq));
	const ServiceFrame moved = one(other);
	CHECK(moved.kind == ServiceFrameKind::response && moved.request_id == 9 && envelope_of(moved).trace.empty());
	work.update([](ChainTree& tree) { CHECK(tree.set_result("1.1", Json::object({ { "n", 1 } })) == ChainChange::ok); });
	CHECK_EQ(envelope_of(one(other)).trace.size(), 1u);
	CHECK(peer->wait_frames(1, 150).empty());
	peer.reset();
	other.close();
	work.update([](ChainTree& tree) { CHECK(tree.finish("1.1", 5) == ChainChange::ok); });
	RawPeer third(f.keys, f.port);
	ask_read(third, 1, "c-1", static_cast<int>(before.seq));
	const ChainEnvelope rest = envelope_of(one(third));
	CHECK(rest.state == ChainState::pending && rest.trace.size() == 1 && rest.trace[0].status == UnitStatus::succeeded);
	ask_read(third, 2, "c-1", static_cast<int>(rest.seq));	//同じ接続の別の番号へ移す。前の番号は使い終わる
	CHECK_EQ(one(third).request_id, 2u);
	ask_read(third, 1, "c-1", static_cast<int>(rest.seq));
	CHECK_EQ(one(third).request_id, 1u);
}

TEST(chain_service_refusals, "チェーンの受付: ctx・権限・識別・上限の誤りを、決まった番号で断る") {
	ChainFixture f([](ChainServiceOperation& operation, ChainServiceOptions&, ServiceServerOptions&) { operation.declaration.required_units = 2; });
	RawPeer peer(f.keys, f.port);
	const auto refused = [&](std::uint32_t id, const Json& params) {
		ask(peer, id, kScene, params);
		return error_code(one(peer));
	};
	CHECK_EQ(refused(1, Json::object()), code(ChainError::invalid_argument));
	CHECK_EQ(refused(2, Json::object({ { "ctx", Json::object({ { "chain", "c-1" }, { "call", "1" }, { "unitLimit", 256 }, { "extra", 1 } }) } })), code(ChainError::invalid_argument));
	CHECK_EQ(refused(3, scene_params("c-1", { { "forbidden", true } })), 0x7300);
	CHECK_EQ(refused(4, Json::object({ { "ctx", Json::object({ { "chain", "c-1" }, { "call", "1" }, { "unitLimit", 1 } }) } })), code(ChainError::limit_exceeded));
	ask(peer, 5, kScene, scene_params("c-1"));
	f.wait_begun();
	CHECK_EQ(refused(6, scene_params("c-1", { { "project", "other" } })), code(ChainError::conflict));
	ask(peer, 7, kScene, scene_params("c-1", { { "waitMs", 1 } }));	//待ち方だけが違う同じ要求。実行しない
	CHECK_EQ(peer.wait_frames(2).size(), 2u);
	ask_read(peer, 8, "c-9", 0);
	CHECK_EQ(error_code(one(peer)), code(ChainError::not_found));
	ask(peer, 9, kReadChainOperation, Json::object({ { "chain", "c-1" } }));
	CHECK_EQ(error_code(one(peer)), code(ChainError::invalid_argument));
	peer.request(10, { kReadChainOperation, 2, kGood, "", cbor(Json::object()) });
	CHECK_EQ(error_code(one(peer)), code(ChainError::version_unsupported));
	peer.request(11, { kReadChainOperation, 1, "nobody", "", cbor(Json::object()) });
	CHECK_EQ(error_code(one(peer)), code(ChainError::unauthenticated));
	std::lock_guard<std::mutex> lock(f.mu);
	CHECK_EQ(f.begun.size(), 1u);
}

TEST(chain_service_cancel, "チェーンの受付: 取消を操作へ伝え、止まったことを確かめてから終える") {
	ChainFixture f;
	RawPeer peer(f.keys, f.port);
	ask(peer, 1, kScene, scene_params("c-1"));
	const ChainWork work = f.wait_begun();
	start_with(work, "scene-graph");
	one(peer);
	ask_cancel(peer, 2, "c-1");
	const auto reply = parse_cancel_chain_reply(from_cbor(one(peer).body));
	CHECK(reply.value && reply.value->disposition == CancelDisposition::requested && reply.value->state == ChainState::pending);
	const std::vector<std::string> units = f.wait_stopped();
	for (const std::string& name : units) work.update([name](ChainTree& tree) { (void)tree.confirm_cancelled(name, UnitEffect::none, 9); });
	ChainState state = ChainState::pending;
	for (int i = 0; i < 5 && state == ChainState::pending; ++i) {
		for (const ServiceFrame& frame : peer.wait_frames(1)) state = envelope_of(frame).state;
	}
	CHECK(state == ChainState::cancelled);
	ask_cancel(peer, 3, "c-1");
	CHECK(parse_cancel_chain_reply(from_cbor(one(peer).body)).value->disposition == CancelDisposition::already_terminal);
}

TEST(chain_service_deadline, "チェーンの受付: 完了の期限が来たら timed_out を知らせ、動いている単位を止めさせる") {
	ChainFixture f([](ChainServiceOperation& operation, ChainServiceOptions&, ServiceServerOptions&) {
		operation.declaration.wait_ms = 10;
		operation.declaration.timeout_ms = 200;
	});
	RawPeer peer(f.keys, f.port);
	ask(peer, 1, kScene, scene_params("c-1"));
	start_with(f.wait_begun(), "scene-graph");
	std::vector<ServiceFrame> frames = peer.wait_frames(2);
	CHECK_EQ(frames.size(), 2u);
	CHECK(!frames.empty() && envelope_of(frames.back()).state == ChainState::timed_out);
	const std::vector<std::string> units = f.wait_stopped();
	CHECK(std::find(units.begin(), units.end(), "1.1") != units.end());
}

TEST(chain_service_subject, "チェーンの受付: 利用者の証明が失効したら根の行だけを知らせ、ほかの利用者には有無も見せない") {
	ChainFixture f;
	RawPeer peer(f.keys, f.port);
	ask(peer, 1, kScene, scene_params("c-1"), kUser);
	const ChainWork work = f.wait_begun();
	start_with(work, "scene-graph");
	one(peer);
	ask_read(peer, 2, "c-1", 0);
	CHECK_EQ(error_code(one(peer)), code(ChainError::not_found));
	ask_read(peer, 3, "c-1", 0, "user:other");
	CHECK_EQ(error_code(one(peer)), code(ChainError::not_found));
	f.chains->revoke_subject("km");
	for (const std::string& name : f.wait_stopped()) work.update([name](ChainTree& tree) { (void)tree.confirm_cancelled(name, UnitEffect::none, 9); });
	const ChainEnvelope notice = envelope_of(one(peer));
	CHECK(notice.state == ChainState::failed && notice.trace.size() == 1 && !notice.data);
	CHECK(notice.trace[0].error && notice.trace[0].error->kind == "subject-revoked");
}

TEST(chain_service_durable, "チェーンの受付: durable は、受付を保存してから始め、書けない間は何も送らない") {
	const auto durable = [](ChainServiceOperation& operation, ChainServiceOptions&, ServiceServerOptions&) { operation.declaration.durable = true; };
	std::vector<ChainRecord> records;
	{
		ChainFixture f(durable);
		f.store_works = false;
		RawPeer peer(f.keys, f.port);
		ask(peer, 1, kScene, scene_params("c-1"));
		CHECK(wait_until([&] { return f.saves.load() >= 3; }));	//間を置いて書き直す
		CHECK(peer.wait_frames(1, 100).empty());
		{
			std::lock_guard<std::mutex> lock(f.mu);
			CHECK(f.begun.empty());
		}
		f.store_works = true;
		const ChainWork work = f.wait_begun();
		start_with(work, "scene-graph");
		const ChainEnvelope pending = envelope_of(peer.wait_for(1));	//規定時間は過ぎているので、続きの push が一緒に届くことがある
		CHECK(pending.state == ChainState::pending);
		ask_cancel(peer, 2, "c-1");
		peer.wait_for(2);
		f.wait_stopped();
		std::lock_guard<std::mutex> lock(f.mu);
		records = { f.saved.back() };	//取消の答えは、その記録が書けた後に届く
		CHECK_EQ(records[0].cancel_id, "x-1");
		CHECK(records[0].envelope.seq >= pending.seq);
	}
	//再起動の後。途中だったものは interrupted で読める
	ChainFixture f(durable, records);
	RawPeer peer(f.keys, f.port);
	ask_read(peer, 1, "c-1", 0);
	const ChainEnvelope after = envelope_of(one(peer));
	CHECK(after.state == ChainState::failed);
	ask(peer, 2, kScene, scene_params("c-1"));	//同じ要求を出し直しても、実行しない
	CHECK(envelope_of(one(peer)).state == ChainState::failed);
	std::lock_guard<std::mutex> lock(f.mu);
	CHECK(f.begun.empty());
}

TEST(chain_service_slow_reader, "チェーンの受付: 受け手が読まない間は最新の行にまとめ、読み始めたら全体が一致する") {
	ChainFixture f([](ChainServiceOperation&, ChainServiceOptions& chains, ServiceServerOptions& options) {
		chains.host.max_chain_bytes = 32 * 1024 * 1024;
		options.link.high_water = 256 * 1024;
	});
	RawPeer peer(f.keys, f.port, 32 * 1024);
	ask(peer, 1, kScene, scene_params("c-1"));
	const ChainWork work = f.wait_begun();
	start_with(work, "scene-graph");
	std::map<std::string, ChainUnit> units;
	const auto apply = [&](const ServiceFrame& frame) {
		const ChainEnvelope envelope = envelope_of(frame);
		for (const ChainUnit& row : envelope.trace) units[row.unit] = row;
		return envelope;
	};
	apply(one(peer));
	peer.pause_read(true);
	const std::string filler(200 * 1024, 'x');	//合計 12 MB。OS の送受信バッファには収まらない
	constexpr int kDetails = 60;
	for (int i = 1; i <= kDetails; ++i) {
		work.update([i, filler](ChainTree& tree) {
			const auto added = tree.add("1.1", unit("scene-detail", "s" + std::to_string(i)), 1);
			CHECK(tree.set_result(added.unit, Json::object({ { "text", filler } })) == ChainChange::ok);
		});
	}
	for (int i = 1; i <= kDetails; ++i) work.update([i](ChainTree& tree) { CHECK(tree.finish("1.1." + std::to_string(i), 2) == ChainChange::ok); });
	finish_all(work, "1.1");
	f.lt.loop().dispatch_sync([] {});	//積んだ update がすべて済むのを待つ
	peer.pause_read(false);
	ChainState state = ChainState::pending;
	std::size_t frames = 0;
	for (int i = 0; i < 200 && state == ChainState::pending; ++i) {
		for (const ServiceFrame& frame : peer.wait_frames(1)) {
			state = apply(frame).state;
			++frames;
		}
	}
	CHECK(state == ChainState::succeeded);
	CHECK_EQ(units.size(), static_cast<std::size_t>(kDetails) + 2);
	for (const auto& [name, row] : units) CHECK(is_terminal(row.status));
	CHECK(frames < static_cast<std::size_t>(kDetails) * 2);	//まとめている
	CHECK(!peer.wait_closed(50));
}

TEST(chain_service_setup, "チェーンの受付: 使えない宣言は、理由つきで断る") {
	const ServiceKeys keys;
	LoopThread lt;
	auto made = ServiceServer::create(lt.loop(), server_options(keys), check_test_credentials);
	auto service = ChainService::create(lt.loop(), *made.server, {});
	CHECK(service.chains != nullptr);
	CHECK(!ChainService::create(lt.loop(), *made.server, {}).problem.empty());
	const auto good = [] {
		ChainServiceOperation operation;
		operation.declaration = { .operation = kScene, .contract_version = 1, .root_name = "scene-structure", .timeout_ms = 1000 };
		operation.errors = kTestErrors;
		operation.begin = [](const ChainWork&, const Json&) {};
		return operation;
	};
	const auto problem = [&](const std::function<void(ChainServiceOperation&)>& change) {
		ChainServiceOperation operation = good();
		change(operation);
		return service.chains->add(std::move(operation)).value_or("");
	};
	CHECK(!problem([](ChainServiceOperation& o) { o.begin = nullptr; }).empty());
	CHECK(!problem([](ChainServiceOperation& o) { o.declaration.timeout_ms = 0; }).empty());
	CHECK(!problem([](ChainServiceOperation& o) { o.declaration.root_name = "Scene"; }).empty());
	CHECK(!problem([](ChainServiceOperation& o) { o.declaration.cancellable = true; }).empty());
	CHECK(!problem([](ChainServiceOperation& o) { o.declaration.durable = true; }).empty());
	CHECK(!problem([](ChainServiceOperation& o) { o.errors = {}; }).empty());
	CHECK_EQ(problem([](ChainServiceOperation&) {}), "");
	CHECK(!problem([](ChainServiceOperation&) {}).empty());	//同じ番号
	made.server->close();
}
