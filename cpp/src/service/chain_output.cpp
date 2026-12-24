// Domain: service-connection
//ChainHost が決めたことを、接続・時計・操作へ伝える
#include <algorithm>
#include <limits>
#include <set>
#include <utility>

#include "chain_core.hpp"

namespace portus {

namespace {

//時計が大きく動いても、遅くともこの間隔で見直す
constexpr std::int64_t kMaxTimerMs = 60000;

}

void ChainService::Core::process(ChainHostOutput out) {
	std::set<std::uint64_t> touched;
	for (ChainOutgoing& frame : out.frames) {
		touched.insert(frame.to.connection);
		if (frame.error) {
			const ChainError error = *frame.error;
			server.fail(frame.to.connection, frame.to.request_id, { static_cast<std::uint16_t>(error), chain_error_retryable(error), to_string(error), Json::array() });
		} else {
			server.reply(frame.to.connection, frame.to.request_id, frame.kind, std::move(frame.body), false);
		}
	}
	for (const ChainDestination& done : out.released) server.release(done.connection, done.request_id);
	for (const std::uint64_t connection : touched) {
		if (server.congested(connection)) set_writable(connection, false);
	}
	for (const ChainKey& key : out.save) save(key);
	for (const ChainKey& key : out.check) tell_stops(key);
	for (const ChainKey& key : out.forget) forget(key);
	arm_timer();
}

void ChainService::Core::set_writable(std::uint64_t connection, bool writable) {
	if (stopping.load()) return;
	ChainHostOutput out;
	host.set_writable(connection, writable, chain_now_ms(), out);
	process(std::move(out));
}

void ChainService::Core::tell_stops(const ChainKey& key) {
	ChainTree* tree = host.tree(key);
	const auto found = running.find(key);
	if (!tree || found == running.end()) return;
	const std::vector<std::string> units = tree->take_stops();
	const auto operation = found->second;
	if (!units.empty() && operation->stop) operation->stop(ChainWork(weak_from_this(), key), units);
	drop_finished(key);
}

void ChainService::Core::arm_timer() {
	const auto due = host.next_due();
	if (!due || stopping.load() || (timer != 0 && timer_due_ms <= *due)) return;	//早すぎる分には、そのとき見直す
	if (timer != 0) loop.cancel_timer(timer);
	const std::int64_t delay = std::clamp<std::int64_t>(*due - chain_now_ms(), 0, kMaxTimerMs);
	timer_due_ms = *due;
	const std::weak_ptr<Core> weak = weak_from_this();
	timer = loop.set_timer(static_cast<int>(delay), [weak] {
		if (const auto self = weak.lock()) self->on_timer();
	});
}

void ChainService::Core::on_timer() {
	timer = 0;
	ChainHostOutput out;
	host.poll(chain_now_ms(), out);
	process(std::move(out));
}

}
