// Domain: service-chain
#include "portus/chain_tree.hpp"

#include <string>
#include <vector>

#include "test.hpp"

using portus::ChainChange;
using portus::ChainEnvelope;
using portus::ChainProblem;
using portus::ChainState;
using portus::ChainTree;
using portus::ChainTreeOptions;
using portus::Json;
using portus::UnitEffect;
using portus::UnitSpec;
using portus::UnitStatus;

using Units = std::vector<std::string>;

static UnitSpec spec(std::string name, std::string after = "", bool start = false) {
	UnitSpec out;
	out.name = std::move(name);
	out.after = std::move(after);
	out.start = start;
	return out;
}

static UnitSpec optional_spec(std::string name) {
	UnitSpec out = spec(std::move(name));
	out.required = false;
	return out;
}

static UnitSpec call_spec(std::string name, std::size_t limit) {
	UnitSpec out = spec(std::move(name));
	out.req = portus::UnitRequest{ "excubitor", "StartService", Json::object({ { "service", "cernere" } }) };
	out.call_unit_limit = limit;
	return out;
}

static ChainTreeOptions options(std::size_t limit = 256, bool read_only = true) {
	ChainTreeOptions out;
	out.unit_limit = limit;
	out.read_only = read_only;
	return out;
}

//根を始めた木
static ChainTree started(std::size_t limit = 256, const std::string& call = "1") {
	ChainTree tree("c-81", call, "scene-structure", options(limit));
	CHECK(tree.take_ready() == Units{ call });
	CHECK_EQ(tree.start(call, 0), ChainChange::ok);
	return tree;
}

static std::string add(ChainTree& tree, const std::string& parent, const UnitSpec& unit) {
	const auto added = tree.add(parent, unit, 0);
	CHECK_EQ(added.change, ChainChange::ok);
	return added.unit;
}

static UnitStatus status(const ChainTree& tree, const std::string& unit) {
	const auto* row = tree.find(unit);
	CHECK(row != nullptr);
	return row ? row->status : UnitStatus::accepted;
}

static void run(ChainTree& tree, const std::string& unit) {
	CHECK_EQ(tree.start(unit, 1), ChainChange::ok);
	CHECK_EQ(tree.finish(unit, 2), ChainChange::ok);
}

//どの封筒も、受け手の検査を通る
static void check_envelope(const ChainTree& tree) {
	const auto envelope = tree.envelope();
	CHECK_EQ(envelope.trace.size(), tree.unit_count());
	const auto parsed = portus::parse_chain_envelope(portus::to_json(envelope));
	CHECK_EQ(parsed.problem, "");
	CHECK(parsed.value == envelope);
	if (tree.finished()) CHECK_EQ(envelope.trace.back().unit, tree.call());
}

TEST(chain_tree_example, "chain_tree: 仕様の例のとおりに seq が付き、詳細より先にシーングラフの結果が読める") {
	ChainTree tree = started();
	CHECK_EQ(tree.seq(), 2u);
	const auto check = add(tree, "1", spec("spec-check", "", true));
	const auto fragments = add(tree, "1", spec("fragments", check));
	const auto structure = add(tree, "1", spec("structure", fragments));
	const auto graph = add(tree, "1", spec("scene-graph", structure));
	CHECK(tree.take_ready().empty());
	CHECK_EQ(tree.start(fragments, 1), ChainChange::wrong_state);
	CHECK_EQ(tree.set_result(check, Json::object({ { "specs", 12 } })), ChainChange::ok);
	CHECK_EQ(tree.finish(check, 1), ChainChange::ok);
	CHECK(tree.take_ready() == Units{ fragments });
	run(tree, fragments);
	run(tree, structure);
	CHECK_EQ(tree.start(graph, 3), ChainChange::ok);
	CHECK_EQ(tree.set_result(graph, Json::object({ { "scenes", 5 } })), ChainChange::ok);
	const std::uint64_t before_details = tree.seq();
	Units details;
	for (const char* key : { "s1", "s2", "s3", "s4", "s5" }) {
		UnitSpec detail = spec("scene-detail", "", true);
		detail.key = key;
		details.push_back(add(tree, graph, detail));
	}
	CHECK(details == (Units{ "1.4.1", "1.4.2", "1.4.3", "1.4.4", "1.4.5" }));
	CHECK_EQ(tree.finish(graph, 4), ChainChange::ok);
	CHECK_EQ(status(tree, graph), UnitStatus::running);
	CHECK_EQ(tree.envelope(before_details).trace.size(), 5u);
	check_envelope(tree);

	//並列の単位が逆の順に終わる
	for (std::size_t i = details.size(); i-- > 0;) CHECK_EQ(tree.finish(details[i], 5), ChainChange::ok);
	CHECK_EQ(status(tree, graph), UnitStatus::succeeded);
	CHECK(tree.find("1.4.5")->seq < tree.find("1.4.1")->seq);
	CHECK_EQ(tree.finish("1", 6), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::pending);	//data を待つ
	CHECK_EQ(tree.set_data(Json::object({ { "scenes", 5 } }), 7), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::succeeded);
	CHECK_EQ(tree.find("1")->seq, tree.seq());
	CHECK_EQ(tree.urgent_seq(), tree.seq());
	check_envelope(tree);
}

TEST(chain_tree_required_failure, "chain_tree: 必須の単位が失敗すると、後ろは skipped、並列の兄弟は最後まで進み、親は child-failed") {
	ChainTree tree = started();
	const auto a = add(tree, "1", spec("a", "", true));
	const auto b = add(tree, "1", spec("b", "", true));
	const auto after_a = add(tree, "1", spec("after-a", a));
	const auto after_after = add(tree, "1", spec("after-after", after_a));
	CHECK_EQ(tree.finish("1", 1), ChainChange::ok);
	CHECK_EQ(tree.fail(a, ChainProblem{ "broken", true, 500 }, UnitEffect::none, 2), ChainChange::ok);
	CHECK_EQ(status(tree, after_a), UnitStatus::skipped);
	CHECK_EQ(status(tree, after_after), UnitStatus::skipped);
	CHECK_EQ(status(tree, b), UnitStatus::running);
	CHECK_EQ(tree.state(), ChainState::pending);
	CHECK_EQ(tree.set_result(b, Json::object({ { "kept", true } })), ChainChange::ok);
	CHECK_EQ(tree.finish(b, 3), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::failed);
	CHECK_EQ(tree.find("1")->error->kind, "child-failed");
	CHECK_EQ(*tree.find("1")->effect, UnitEffect::none);
	CHECK(tree.find(b)->result.has_value());
	check_envelope(tree);
	//終端は変わらない
	const auto seq = tree.seq();
	CHECK_EQ(tree.finish(a, 4), ChainChange::wrong_state);
	CHECK_EQ(tree.add("1", spec("late"), 4).change, ChainChange::wrong_state);
	tree.cancel(4);
	tree.expire(4);
	CHECK_EQ(tree.seq(), seq);
}

TEST(chain_tree_optional_failure, "chain_tree: 任意の単位の失敗は親を失敗にせず、後ろの単位も始まる") {
	ChainTree tree = started();
	const auto a = add(tree, "1", optional_spec("a"));
	const auto next = add(tree, "1", spec("next", a));
	CHECK_EQ(tree.fail(a, ChainProblem{ "broken", false, {} }, UnitEffect::none, 1), ChainChange::ok);
	CHECK(tree.take_ready() == Units{ next });
	run(tree, next);
	CHECK_EQ(tree.set_data(Json::object(), 3), ChainChange::ok);
	CHECK_EQ(tree.finish("1", 3), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::succeeded);
	CHECK_EQ(status(tree, a), UnitStatus::failed);
	check_envelope(tree);
}

TEST(chain_tree_retry, "chain_tree: 一度目の試行が失敗しても、二度目が成功すれば作業の単位は成功し、後ろが始まる") {
	ChainTree tree = started();
	const auto work = add(tree, "1", spec("work", "", true));
	const auto next = add(tree, "1", spec("next", work));
	const auto first = add(tree, work, optional_spec("attempt"));
	CHECK_EQ(first, "1.1.1");
	CHECK_EQ(tree.start(first, 1), ChainChange::ok);
	CHECK_EQ(tree.fail(first, ChainProblem{ "timeout", true, {} }, UnitEffect::none, 2), ChainChange::ok);
	CHECK_EQ(status(tree, work), UnitStatus::running);
	const auto second = add(tree, work, optional_spec("attempt"));
	run(tree, second);
	CHECK_EQ(tree.finish(work, 4), ChainChange::ok);
	CHECK_EQ(status(tree, work), UnitStatus::succeeded);
	CHECK(tree.take_ready() == Units{ next });
}

TEST(chain_tree_stop_siblings, "chain_tree: 指定した単位の下では、必須の子の失敗で兄弟も止める") {
	ChainTree tree = started();
	UnitSpec group = spec("group", "", true);
	group.stop_siblings_on_failure = true;
	const auto parent = add(tree, "1", group);
	const auto a = add(tree, parent, spec("a", "", true));
	const auto b = add(tree, parent, spec("b", "", true));
	const auto c = add(tree, parent, spec("c"));
	CHECK_EQ(tree.finish(parent, 1), ChainChange::ok);
	CHECK_EQ(tree.fail(a, ChainProblem{ "broken", false, {} }, UnitEffect::none, 2), ChainChange::ok);
	CHECK(tree.take_stops() == Units{ b });
	CHECK_EQ(status(tree, c), UnitStatus::skipped);
	CHECK_EQ(tree.confirm_cancelled(b, UnitEffect::partial, 3), ChainChange::ok);
	CHECK_EQ(status(tree, parent), UnitStatus::failed);
	CHECK_EQ(tree.find(parent)->error->kind, "child-failed");
	CHECK_EQ(*tree.find(parent)->effect, UnitEffect::partial);
	CHECK(!tree.cancel_requested());
}

TEST(chain_tree_cancel, "chain_tree: 取消は始めていない単位を skipped にし、動いている単位が止まるのを待って cancelled にする") {
	ChainTree tree = started();
	const auto done = add(tree, "1", spec("done", "", true));
	CHECK_EQ(tree.finish(done, 1), ChainChange::ok);
	const auto running = add(tree, "1", spec("running", "", true));
	const auto waiting = add(tree, "1", spec("waiting", running));
	CHECK_EQ(tree.finish("1", 1), ChainChange::ok);
	tree.cancel(2);
	CHECK(tree.take_stops() == (Units{ running, "1" }));	//根は data がまだ無い
	CHECK_EQ(status(tree, done), UnitStatus::succeeded);
	CHECK_EQ(status(tree, waiting), UnitStatus::skipped);
	CHECK_EQ(tree.state(), ChainState::pending);
	CHECK_EQ(tree.add("1", spec("late"), 2).change, ChainChange::wrong_state);
	CHECK_EQ(tree.confirm_cancelled(running, UnitEffect::none, 3), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::cancelled);
	check_envelope(tree);
}

TEST(chain_tree_cancel_races, "chain_tree: 取消と競合して先に終われば、その結果を根の状態にする") {
	ChainTree tree = started();
	const auto work = add(tree, "1", spec("work", "", true));
	tree.cancel(1);
	CHECK_EQ(tree.finish(work, 2), ChainChange::ok);
	CHECK_EQ(tree.set_data(Json::object(), 2), ChainChange::ok);
	CHECK_EQ(tree.finish("1", 2), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::succeeded);

	//始める前の取消
	ChainTree unstarted("c", "1", "root", options());
	unstarted.cancel(1);
	CHECK_EQ(unstarted.state(), ChainState::cancelled);
	CHECK(unstarted.take_ready().empty());
	check_envelope(unstarted);
}

TEST(chain_tree_expire, "chain_tree: 期限では確認を待たず、始めた単位を timed_out (effect は unknown)、始めていない単位を skipped にする") {
	ChainTree tree = started();
	const auto group = add(tree, "1", spec("group", "", true));
	const auto stuck = add(tree, group, spec("stuck", "", true));
	const auto waiting = add(tree, group, spec("waiting", stuck));
	CHECK_EQ(tree.finish(group, 1), ChainChange::ok);
	tree.cancel(1);
	(void)tree.take_stops();
	tree.expire(2);
	CHECK_EQ(tree.state(), ChainState::timed_out);
	CHECK_EQ(status(tree, stuck), UnitStatus::timed_out);
	CHECK_EQ(*tree.find(stuck)->effect, UnitEffect::unknown);
	CHECK_EQ(status(tree, group), UnitStatus::timed_out);
	CHECK_EQ(status(tree, waiting), UnitStatus::skipped);
	CHECK_EQ(tree.confirm_cancelled(stuck, UnitEffect::none, 3), ChainChange::wrong_state);
	check_envelope(tree);

	ChainTree other = started();
	const auto work = add(other, "1", spec("work", "", true));
	other.expire(1);
	CHECK(other.take_stops() == (Units{ work, "1" }));
}

TEST(chain_tree_revoke, "chain_tree: 利用者の証明が失効したら、止めてから subject-revoked で終え、根の行だけの封筒を作る") {
	ChainTree tree = started();
	const auto work = add(tree, "1", spec("work", "", true));
	CHECK_EQ(tree.set_data(Json::object({ { "private", 1 } }), 1), ChainChange::ok);
	CHECK_EQ(tree.finish("1", 1), ChainChange::ok);
	tree.revoke(2);
	CHECK(tree.take_stops() == Units{ work });
	CHECK_EQ(tree.finish(work, 3), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::failed);
	const auto notice = tree.root_only_envelope();
	CHECK_EQ(notice.trace.size(), 1u);
	CHECK_EQ(notice.trace[0].error->kind, "subject-revoked");
	CHECK(!notice.data.has_value());
	CHECK(portus::parse_chain_envelope(portus::to_json(notice)).value.has_value());

	ChainTree expired = started();
	expired.revoke(1);
	expired.expire(2);
	CHECK_EQ(expired.find("1")->error->kind, "subject-revoked");
}

TEST(chain_tree_limits, "chain_tree: 数か深さの上限に達したら足さずに、親を unit-limit で失敗にする") {
	ChainTree tree = started(3);
	const auto group = add(tree, "1", spec("group", "", true));
	const auto running = add(tree, group, spec("running", "", true));
	CHECK_EQ(tree.units_left(), 0u);
	CHECK_EQ(tree.add(group, spec("over"), 1).change, ChainChange::limit);
	CHECK_EQ(status(tree, group), UnitStatus::running);
	CHECK_EQ(tree.finish(running, 2), ChainChange::ok);
	CHECK_EQ(status(tree, group), UnitStatus::failed);
	CHECK_EQ(tree.find(group)->error->kind, "unit-limit");
	CHECK_EQ(tree.unit_count(), 3u);

	ChainTree deep = started(256, "1.1.1.1.1.1.1");
	const auto last = add(deep, "1.1.1.1.1.1.1", spec("last", "", true));
	CHECK_EQ(deep.add(last, spec("over"), 1).change, ChainChange::limit);
	CHECK_EQ(deep.find(last)->error->kind, "unit-limit");
}

TEST(chain_tree_rejects_bad_units, "chain_tree: 仕様に反する単位と、大きすぎる値を足さない") {
	ChainTreeOptions small = options();
	small.max_value_bytes = 16;
	small.max_total_bytes = 24;
	ChainTree tree("c", "1", "root", small);
	CHECK_EQ(tree.start("1", 0), ChainChange::ok);
	const auto a = add(tree, "1", spec("a", "", true));
	const auto b = add(tree, a, spec("b", "", true));
	const auto seq = tree.seq();
	CHECK_EQ(tree.add("1", spec("x", b), 1).change, ChainChange::invalid);	//別の親の単位
	CHECK_EQ(tree.add("1", spec("x", "1.9"), 1).change, ChainChange::invalid);	//まだ無い兄弟
	CHECK_EQ(tree.add("1", spec("x", "1"), 1).change, ChainChange::invalid);
	CHECK_EQ(tree.add("1", spec("Bad"), 1).change, ChainChange::invalid);
	CHECK_EQ(tree.add("1.7", spec("x"), 1).change, ChainChange::no_unit);
	CHECK_EQ(tree.set_result("1", Json::object()), ChainChange::invalid);	//根は set_data
	CHECK_EQ(tree.set_result(b, Json(1)), ChainChange::invalid);
	CHECK_EQ(tree.set_result(b, Json::object({ { "a", std::string(20, 'x') } })), ChainChange::too_large);
	CHECK_EQ(tree.set_result(b, Json::object({ { "a", 1.5 } })), ChainChange::too_large);
	CHECK_EQ(tree.seq(), seq);
	CHECK_EQ(tree.set_result(b, Json::object({ { "a", std::string(10, 'x') } })), ChainChange::ok);
	CHECK_EQ(tree.set_result(b, Json::object()), ChainChange::wrong_state);	//一度だけ
	CHECK_EQ(tree.set_data(Json::object({ { "a", std::string(10, 'x') } }), 1), ChainChange::too_large);	//合計
	for (int i = 0; i < 20; ++i) CHECK_EQ(tree.set_data(Json::object({ { "a", i } }), 1), ChainChange::ok);	//置き換えた分は数えない
}

TEST(chain_tree_remote_call, "chain_tree: 相手の行を自分の番号で写し、呼び出しの単位の終わり方を相手の根から取る") {
	ChainTree tree = started(10);
	const auto call = add(tree, "1", call_spec("start", 4));
	CHECK_EQ(tree.units_left(), 5u);
	CHECK_EQ(tree.add(call, spec("mine"), 0).change, ChainChange::invalid);	//下に足せるのは相手だけ
	CHECK_EQ(tree.start(call, 1), ChainChange::ok);
	CHECK(!tree.find(call)->res->observed);
	CHECK_EQ(tree.finish(call, 1), ChainChange::invalid);

	ChainTree remote("c-81", call, "start-service", options(4));
	CHECK_EQ(remote.start(call, 1), ChainChange::ok);
	const auto launch = add(remote, call, spec("launch", "", true));
	CHECK_EQ(remote.set_result(launch, Json::object({ { "pid", 42 }, { "secret", "x" } })), ChainChange::ok);
	const auto filter = [](portus::ChainUnit& row) {
		if (row.result) row.result = Json::object({ { "pid", row.result->at("pid") } });
	};
	CHECK_EQ(tree.observe(call, remote.envelope(), filter, 2), ChainChange::ok);
	CHECK(tree.find(call)->res->observed);
	CHECK_EQ(status(tree, call), UnitStatus::running);
	CHECK_EQ(tree.find("1.1.1")->result->dump(), R"({"pid":42})");
	check_envelope(tree);
	//同じ封筒をもう一度写しても、番号を使わない
	const auto seq = tree.seq();
	CHECK_EQ(tree.observe(call, remote.envelope(), filter, 2), ChainChange::ok);
	CHECK_EQ(tree.seq(), seq);

	const auto sent = remote.seq();
	CHECK_EQ(remote.finish(launch, 3), ChainChange::ok);
	CHECK_EQ(remote.set_data(Json::object({ { "pid", 42 } }), 3), ChainChange::ok);
	CHECK_EQ(remote.finish(call, 3), ChainChange::ok);
	CHECK_EQ(tree.observe(call, remote.envelope(sent), filter, 4), ChainChange::ok);
	CHECK_EQ(status(tree, call), UnitStatus::succeeded);
	CHECK_EQ(tree.find(call)->name, "start");
	CHECK_EQ(tree.find(call)->result->at("pid").as_number(), 42);
	CHECK_EQ(tree.units_left(), 7u);	//使わなかった分が戻る
	check_envelope(tree);
}

TEST(chain_tree_remote_rejects, "chain_tree: 別の呼び出しの封筒と、渡した数を超える行を写さない") {
	ChainTree tree = started(10);
	const auto call = add(tree, "1", call_spec("start", 2));
	ChainEnvelope envelope;
	envelope.chain = "c-81";
	envelope.call = call;
	envelope.seq = 3;
	envelope.trace.push_back(portus::ChainUnit{ call, "r", "", "", UnitStatus::running, 1, {}, {}, {}, {}, {}, {}, {} });
	CHECK_EQ(tree.observe(call, envelope, nullptr, 1), ChainChange::wrong_state);	//まだ始めていない
	CHECK_EQ(tree.start(call, 1), ChainChange::ok);
	ChainEnvelope other = envelope;
	other.chain = "c-82";
	CHECK_EQ(tree.observe(call, other, nullptr, 1), ChainChange::invalid);
	ChainEnvelope many = envelope;
	for (int i = 1; i <= 2; ++i) many.trace.push_back(portus::ChainUnit{ call + "." + std::to_string(i), "r", "", "", UnitStatus::running, static_cast<std::uint64_t>(i + 1), {}, {}, {}, {}, {}, {}, {} });
	const auto seq = tree.seq();
	CHECK_EQ(tree.observe(call, many, nullptr, 1), ChainChange::invalid);
	CHECK_EQ(tree.seq(), seq);
	many.trace.pop_back();
	CHECK_EQ(tree.observe(call, many, nullptr, 1), ChainChange::ok);

	//相手が根の行だけで終わりを知らせた (subject-revoked)。残った行は確かめられないまま閉じる
	ChainEnvelope notice = envelope;
	notice.state = ChainState::failed;
	notice.trace[0].status = UnitStatus::failed;
	notice.trace[0].seq = 3;
	notice.trace[0].error = ChainProblem{ "subject-revoked", false, {} };
	notice.trace[0].effect = UnitEffect::none;
	CHECK_EQ(tree.observe(call, notice, portus::keep_chain_outline, 2), ChainChange::ok);
	CHECK_EQ(status(tree, call), UnitStatus::failed);
	CHECK_EQ(status(tree, call + ".1"), UnitStatus::failed);
	CHECK_EQ(*tree.find(call + ".1")->effect, UnitEffect::unknown);
	check_envelope(tree);
}

TEST(chain_tree_refused, "chain_tree: 相手が error で拒否したら refused と番号を残す") {
	ChainTree tree = started();
	const auto call = add(tree, "1", call_spec("start", 4));
	CHECK_EQ(tree.finish("1", 1), ChainChange::ok);
	CHECK_EQ(tree.start(call, 1), ChainChange::ok);
	CHECK_EQ(tree.refuse(call, 0x0406, false, 2), ChainChange::ok);
	CHECK_EQ(tree.find(call)->error->kind, "refused");
	CHECK_EQ(*tree.find(call)->res->code, 0x0406);
	CHECK_EQ(tree.state(), ChainState::failed);
	check_envelope(tree);
}

TEST(chain_tree_effects, "chain_tree: 残った副作用は、書かれていなければ unknown、混ざれば partial とまとめる") {
	for (const auto& [effect, expected] : std::vector<std::pair<std::optional<UnitEffect>, UnitEffect>>{
			 { std::nullopt, UnitEffect::unknown }, { UnitEffect::committed, UnitEffect::partial }, { UnitEffect::none, UnitEffect::none } }) {
		ChainTree tree("c", "1", "root", options(256, false));
		CHECK_EQ(tree.start("1", 0), ChainChange::ok);
		const auto a = add(tree, "1", spec("a", "", true));
		const auto b = add(tree, "1", spec("b", "", true));
		CHECK_EQ(tree.finish("1", 1), ChainChange::ok);
		CHECK_EQ(tree.finish(a, 1, effect), ChainChange::ok);
		CHECK_EQ(tree.fail(b, ChainProblem{ "broken", false, {} }, UnitEffect::none, 1), ChainChange::ok);
		CHECK_EQ(*tree.find("1")->effect, expected);
	}
}

TEST(chain_tree_restore, "chain_tree: 保存した封筒から戻すと、終端はそのまま、途中なら interrupted で終わり、番号は続きから付く") {
	ChainTree tree = started();
	const auto a = add(tree, "1", spec("a", "", true));
	const auto b = add(tree, "1", spec("b", a));
	const auto saved = tree.envelope();
	auto restored = ChainTree::restore(saved, options(), 9);
	CHECK(restored.has_value());
	CHECK_EQ(restored->state(), ChainState::failed);
	CHECK_EQ(restored->find("1")->error->kind, "interrupted");
	CHECK_EQ(status(*restored, a), UnitStatus::failed);
	CHECK_EQ(status(*restored, b), UnitStatus::skipped);
	CHECK_EQ(restored->seq(), saved.seq + 3);
	CHECK(restored->take_stops().empty());
	check_envelope(*restored);

	const auto finished = restored->envelope();
	const auto again = ChainTree::restore(finished, options(), 10);
	CHECK(again && again->envelope() == finished);
	CHECK(!ChainTree::restore(ChainEnvelope{ "c", "1", 1, ChainState::pending, {}, {} }, options(), 1).has_value());
}

TEST(chain_tree_resume, "chain_tree: 続けると言えば、動いていた単位は動いたまま戻り、終わりまで進む。分からない木は interrupted で終える") {
	const auto resumed = [](const ChainTree& tree) { return *ChainTree::restore(tree.envelope(), options(), 9, portus::ChainRestore::resume); };
	ChainTree tree = started();
	const auto a = add(tree, "1", spec("a", "", true));
	const auto b = add(tree, "1", spec("b", a, true));
	const auto c = add(tree, "1", spec("c", b));
	CHECK_EQ(tree.set_data(Json::object({ { "n", 1 } }), 1), ChainChange::ok);
	CHECK_EQ(tree.finish(a, 1), ChainChange::ok);
	CHECK_EQ(tree.start(b, 1), ChainChange::ok);
	ChainTree on = resumed(tree);
	CHECK(on.envelope() == tree.envelope());
	CHECK(on.take_ready().empty());	//b は動いていて、c はそれを待つ
	CHECK_EQ(on.add("1", spec("d"), 10).change, ChainChange::limit);
	on = resumed(tree);
	CHECK_EQ(on.finish(b, 10), ChainChange::ok);
	CHECK(on.take_ready() == std::vector<std::string>{ c });
	//始める前に止まっても、始めてよい単位が出直す
	on = resumed(on);
	CHECK(on.take_ready() == std::vector<std::string>{ c });
	CHECK_EQ(on.start(c, 11), ChainChange::ok);
	CHECK_EQ(on.finish(c, 12), ChainChange::ok);
	CHECK_EQ(on.finish("1", 12), ChainChange::ok);
	CHECK_EQ(on.state(), ChainState::succeeded);
	check_envelope(on);

	//続けた後は、どの単位も必須として扱う
	ChainTree optional = started();
	const auto extra = add(optional, "1", optional_spec("a"));
	CHECK_EQ(optional.start(extra, 1), ChainChange::ok);
	on = resumed(optional);
	CHECK_EQ(on.set_data(Json::object(), 10), ChainChange::ok);
	CHECK_EQ(on.fail(extra, ChainProblem{ "broken", false, {} }, UnitEffect::none, 10), ChainChange::ok);
	CHECK_EQ(on.finish("1", 10), ChainChange::ok);
	CHECK_EQ(on.state(), ChainState::failed);

	//必須だったかが分からない失敗
	ChainTree failed = started();
	const auto broken = add(failed, "1", spec("a", "", true));
	CHECK_EQ(failed.fail(broken, ChainProblem{ "broken", false, {} }, UnitEffect::none, 1), ChainChange::ok);
	CHECK_EQ(resumed(failed).find("1")->error->kind, "interrupted");
	//ほかのサービスを呼んでいる途中
	ChainTree calling = started();
	const auto call = add(calling, "1", call_spec("start", 4));
	CHECK_EQ(resumed(calling).state(), ChainState::failed);
	CHECK_EQ(calling.start(call, 1), ChainChange::ok);
	CHECK_EQ(resumed(calling).find(call)->error->kind, "interrupted");
}

TEST(chain_tree_continue, "chain_tree: 作り直した木は、保存した姿の続きの番号になる。相手が受け取った終わりと食い違えば断る") {
	const auto build = [](bool failed = false) {
		ChainTree tree = started();
		const auto a = add(tree, "1", spec("a", "", true));
		const auto b = add(tree, "1", optional_spec("b"));
		CHECK_EQ(tree.start(b, 1), ChainChange::ok);
		if (failed) CHECK_EQ(tree.fail(a, ChainProblem{ "broken", false, {} }, UnitEffect::none, 2), ChainChange::ok);
		else CHECK_EQ(tree.finish(a, 2), ChainChange::ok);
		return tree;
	};
	const ChainEnvelope saved = build().envelope();
	ChainTree tree = build();
	CHECK(tree.continue_from(saved));
	CHECK(tree.envelope() == saved);	//変わったことは無い

	//必須でない単位の失敗と、足した単位だけが、続きの番号になる
	tree = build();
	CHECK_EQ(tree.fail("1.2", ChainProblem{ "broken", false, {} }, UnitEffect::none, 3), ChainChange::ok);
	const auto c = add(tree, "1", spec("c", "", true));
	CHECK(tree.continue_from(saved));
	const auto newer = tree.envelope(saved.seq).trace;
	CHECK(newer.size() == 2 && newer[0].unit == "1.2" && newer[0].seq == saved.seq + 1 && newer[1].unit == c && newer[1].seq == saved.seq + 2);
	CHECK_EQ(tree.envelope().seq, saved.seq + 2);
	CHECK_EQ(tree.finish(c, 4), ChainChange::ok);
	CHECK_EQ(tree.set_data(Json::object(), 4), ChainChange::ok);
	CHECK_EQ(tree.finish("1", 4), ChainChange::ok);
	CHECK_EQ(tree.state(), ChainState::succeeded);
	check_envelope(tree);

	CHECK(!build(true).continue_from(saved));	//終わり方が違う
	CHECK(!started().continue_from(saved));		//単位が足りない
	ChainTree renamed = started();
	add(renamed, "1", spec("a", "", true));
	add(renamed, "1", spec("other", "", true));
	CHECK(!renamed.continue_from(saved));
	CHECK(!started(256, "1.4").continue_from(saved));
}

TEST(chain_tree_value_shape, "chain_tree: 封筒に入れると受け手の上限を超える値を、入れる前に断る") {
	const auto nested = [](int levels) {
		Json value = 1;
		for (int i = 0; i < levels; ++i) value = Json::object({ { "a", value } });
		return value;
	};
	ChainTree tree = started();
	const auto a = add(tree, "1", spec("a", "", true));
	CHECK_EQ(tree.set_result(a, nested(13)), ChainChange::too_large);
	CHECK_EQ(tree.set_result(a, nested(12)), ChainChange::ok);
	Json::Array many(20000, Json(1));
	CHECK_EQ(tree.set_data(Json::object({ { "n", Json(std::move(many)) } }), 1), ChainChange::too_large);
	UnitSpec bad = call_spec("call", 2);
	bad.req->operation = "";
	CHECK_EQ(tree.add("1", bad, 1).change, ChainChange::invalid);
	bad = call_spec("call", 2);
	bad.req->input = Json(1);
	CHECK_EQ(tree.add("1", bad, 1).change, ChainChange::invalid);
	CHECK_EQ(tree.fail(a, ChainProblem{ "broken", true, 0 }, UnitEffect::none, 1), ChainChange::invalid);
}

TEST(chain_tree_give_up_call, "chain_tree: 呼ぶ側が待つのをやめても、相手の行を動いたまま残さない") {
	for (const int way : { 0, 1, 2 }) {
		ChainTree tree = started();
		const auto call = add(tree, "1", call_spec("start", 4));
		CHECK_EQ(tree.start(call, 1), ChainChange::ok);
		ChainTree remote("c-81", call, "start-service", options(4));
		CHECK_EQ(remote.start(call, 1), ChainChange::ok);
		(void)add(remote, call, spec("launch", "", true));
		CHECK_EQ(tree.observe(call, remote.envelope(), nullptr, 1), ChainChange::ok);
		CHECK_EQ(tree.finish("1", 1), ChainChange::ok);
		if (way == 0) CHECK_EQ(tree.fail(call, ChainProblem{ "unreachable", true, {} }, UnitEffect::unknown, 2), ChainChange::ok);
		if (way == 1) CHECK_EQ(tree.refuse(call, 0x0407, false, 2), ChainChange::ok);
		if (way == 2) CHECK_EQ(tree.confirm_cancelled(call, UnitEffect::unknown, 2), ChainChange::ok);
		CHECK(tree.finished());
		CHECK_EQ(status(tree, call + ".1"), UnitStatus::failed);
		check_envelope(tree);
	}
}

TEST(chain_tree_remote_result_is_fixed, "chain_tree: 相手が後から大きくした result を写さない") {
	ChainTree tree = started();
	const auto call = add(tree, "1", call_spec("start", 4));
	CHECK_EQ(tree.start(call, 1), ChainChange::ok);
	portus::ChainUnit row{ call + ".1", "r", "", "", UnitStatus::running, 1, {}, {}, {}, Json::object({ { "x", 1 } }), {}, {}, {} };
	CHECK_EQ(tree.observe(call, ChainEnvelope{ "c-81", call, 1, ChainState::pending, {}, { row } }, nullptr, 1), ChainChange::ok);
	const auto bytes = tree.value_bytes();
	row.seq = 2;
	row.result = Json::object({ { "x", std::string(1000, 'x') } });
	CHECK_EQ(tree.observe(call, ChainEnvelope{ "c-81", call, 2, ChainState::pending, {}, { row } }, nullptr, 1), ChainChange::ok);
	CHECK_EQ(tree.find(call + ".1")->result->dump(), R"({"x":1})");
	CHECK_EQ(tree.value_bytes(), bytes);
}

TEST(chain_tree_late_children, "chain_tree: 止まったと確かめた単位には足せず、待つ相手がもう失敗していれば skipped になる") {
	ChainTree tree = started();
	const auto group = add(tree, "1", spec("group", "", true));
	(void)add(tree, group, spec("busy", "", true));
	CHECK_EQ(tree.confirm_cancelled(group, UnitEffect::none, 1), ChainChange::ok);
	CHECK_EQ(tree.add(group, spec("late"), 1).change, ChainChange::wrong_state);

	ChainTree other = started();
	const auto parent = add(other, "1", spec("parent"));	//まだ始めていない親
	const auto a = add(other, parent, spec("a"));
	CHECK_EQ(other.fail(a, ChainProblem{ "broken", false, {} }, UnitEffect::none, 1), ChainChange::ok);
	const auto b = add(other, parent, spec("b", a));
	CHECK_EQ(status(other, b), UnitStatus::skipped);
}

TEST(chain_tree_cancel_then_fail, "chain_tree: 取消で止めた単位があれば、止めた後の失敗でも根は cancelled") {
	ChainTree tree = started();
	const auto work = add(tree, "1", spec("work", "", true));
	(void)add(tree, "1", spec("next", work));
	tree.cancel(1);
	CHECK_EQ(tree.fail(work, ChainProblem{ "broken", false, {} }, UnitEffect::none, 2), ChainChange::ok);
	CHECK_EQ(tree.fail("1", ChainProblem{ "stopped", false, {} }, UnitEffect::none, 2), ChainChange::ok);
	CHECK_EQ(status(tree, work), UnitStatus::failed);
	CHECK_EQ(tree.state(), ChainState::cancelled);
	check_envelope(tree);
}
