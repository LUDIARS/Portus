// Domain: service-connection
//durable なチェーンの保存。1 つのチェーンについては 1 つずつ書き、書けたら ChainHost に知らせる
#include <exception>
#include <utility>

#include "chain_core.hpp"
#include "portus/cbor.hpp"

namespace portus {

void ChainService::Core::save(const ChainKey& key) {
	Saving& saving = savings[key];
	if (saving.running) {
		saving.again = true;
		return;
	}
	auto record = stopping.load() ? std::nullopt : host.record(key);
	if (!record) {
		savings.erase(key);
		return;
	}
	saving.running = true;
	saving.again = false;
	saving.answers_running = std::exchange(saving.answers, {});
	const std::weak_ptr<Core> weak = weak_from_this();
	const bool queued = storing->submit([this, weak, key, record = std::make_shared<const ChainRecord>(std::move(*record))] {
		bool ok = false;
		try {
			ok = options.store.save(*record);
		} catch (const std::exception& error) {
			options.log.error("chain cannot be saved", Json::object({ { "chain", key.chain }, { "error", error.what() } }));
		} catch (...) {
			options.log.error("chain cannot be saved", Json::object({ { "chain", key.chain }, { "error", "unknown exception" } }));
		}
		loop.post([weak, key, seq = record->envelope.seq, ok] {
			if (const auto self = weak.lock()) self->on_saved(key, seq, ok);
		});
	});
	if (!queued) on_saved(key, 0, false);
}

void ChainService::Core::on_saved(const ChainKey& key, std::uint64_t seq, bool ok) {
	const auto found = savings.find(key);
	if (found == savings.end() || stopping.load()) return;
	Saving& saving = found->second;
	saving.running = false;
	if (!ok) {
		//書けなかった分の答えも、次に書けるまで待つ
		std::vector<CancelAnswer> answers = std::exchange(saving.answers_running, {});
		answers.insert(answers.end(), saving.answers.begin(), saving.answers.end());
		saving.answers = std::move(answers);
		saving.running = true;	//間を置く間に、別の保存を始めない
		const std::weak_ptr<Core> weak = weak_from_this();
		loop.set_timer(options.save_retry_ms, [weak, key] {
			const auto self = weak.lock();
			if (!self || self->stopping.load()) return;
			self->savings[key].running = false;
			self->save(key);
		});
		return;
	}
	const std::vector<CancelAnswer> answers = std::exchange(saving.answers_running, {});
	const bool again = saving.again || !saving.answers.empty();
	if (!again) savings.erase(found);
	for (const CancelAnswer& answer : answers) answer_cancel(answer);
	ChainHostOutput out;
	host.saved(key, seq, chain_now_ms(), out);
	if (const auto waiting = unstarted.extract(key)) begin(key, waiting.mapped());
	process(std::move(out));
	if (again && !savings[key].running) save(key);
}

void ChainService::Core::forget(const ChainKey& key) {
	running.erase(key);
	unstarted.erase(key);
	if (!options.store.forget) return;
	const bool queued = !stopping.load() && storing->submit([this, key] {
		try {
			options.store.forget(key);
		} catch (const std::exception& error) {
			options.log.error("chain record cannot be removed", Json::object({ { "chain", key.chain }, { "error", error.what() } }));
		} catch (...) {
			options.log.error("chain record cannot be removed", Json::object({ { "chain", key.chain }, { "error", "unknown exception" } }));
		}
	});
	if (!queued) options.log.warn("chain record is left in the store", Json::object({ { "chain", key.chain } }));
}

void ChainService::Core::answer_cancel(const CancelAnswer& answer) {
	const auto body = cbor_encode(to_json(answer.reply)).bytes;
	if (body) server.reply(answer.connection, answer.request_id, ServiceFrameKind::response, *body, true);
}

}
