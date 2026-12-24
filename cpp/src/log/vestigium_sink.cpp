// Domain: observability
//Vestigium 形式の出力先: 日付ごとのファイルの切り替え、失敗の通知、保持期間の掃除の起動
#include "portus/vestigium.hpp"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "append_file.hpp"
#include "portus/util.hpp"
#include "vestigium_day.hpp"
#include "vestigium_paths.hpp"

namespace portus {

namespace {

long current_process_id() {
#ifdef _WIN32
	return static_cast<long>(_getpid());
#else
	return static_cast<long>(getpid());
#endif
}

//Windows の system_category の文は ANSI コードページの各国語になるので、番号だけを出す
std::string describe(const std::error_code& error) {
#ifdef _WIN32
	if (error.category() == std::system_category()) return "system error " + std::to_string(error.value());
#endif
	return error.message();
}

std::string validated_code(const std::string& code) {
	auto normalized = normalize_vestigium_service_code(code);
	if (!normalized) throw std::invalid_argument("VestigiumSink service_code must match ^[a-z0-9][a-z0-9_-]{0,63}$");
	return std::move(*normalized);
}

int validated_retention(int days) {
	if (days < 0 || days > kVestigiumMaxRetentionDays) throw std::invalid_argument("VestigiumSink retention_days must be 0..3650");
	return days;
}

//上限は steady_clock の刻み (ナノ秒) へ直しても溢れない範囲
std::int64_t validated_sweep_interval(std::int64_t ms) {
	if (ms < 0 || ms > kVestigiumMaxSweepIntervalMs) throw std::invalid_argument("VestigiumSink sweep_interval_ms must be 0..kVestigiumMaxSweepIntervalMs");
	return ms;
}

}

struct VestigiumSink::Impl {
	std::string code;
	std::filesystem::path dir;
	int retention_days = kVestigiumDefaultRetentionDays;
	std::int64_t sweep_interval_ms = kVestigiumSweepIntervalMs;
	bool capture_console = true;
	long pid = 0;

	std::mutex mu;	//以下を守る
	detail::AppendFile file;
	std::string day;
	bool failing = false;
	std::chrono::steady_clock::time_point last_sweep;

	//失敗が続く間は 1 回だけ書く (書けない状態で 1 行ごとに標準エラーを埋めない)
	void report(std::string_view what, const std::error_code& error) {
		if (failing) return;
		failing = true;
		const std::string line = "[vestigium] write failed: " + std::string(what) + ": " + describe(error) + "\n";
		std::fwrite(line.data(), 1, line.size(), stderr);
	}

	//Vestigium の startSweeper と同じく、保持日数か間隔が 0 なら掃除しない
	bool sweeps() const { return retention_days > 0 && sweep_interval_ms > 0; }

	void sweep_now() {
		last_sweep = std::chrono::steady_clock::now();
		(void)sweep_vestigium_logs(dir, retention_days, now_ms());
	}

	void sweep_if_due() {
		if (!sweeps()) return;
		if (std::chrono::steady_clock::now() - last_sweep >= std::chrono::milliseconds(sweep_interval_ms)) sweep_now();
	}

	bool ensure_open(std::int64_t ts) {
		const std::string label = detail::day_label(detail::utc_day_number(ts));
		if (label == day && file.is_open()) return true;
		file.close();
		day = label;
		std::error_code error;
		std::filesystem::create_directories(dir, error);
		if (error) {
			report("mkdir", error);
			return false;
		}
		error = file.open(dir / (label + ".jsonl"));
		if (error) {
			report("open", error);
			return false;
		}
		return true;
	}
};

VestigiumSink::VestigiumSink(VestigiumSinkOptions options) : impl_(std::make_unique<Impl>()) {
	impl_->code = validated_code(options.service_code);
	impl_->retention_days = validated_retention(options.retention_days);
	impl_->sweep_interval_ms = validated_sweep_interval(options.sweep_interval_ms);
	impl_->capture_console = options.capture_console;
	impl_->dir = detail::resolve_vestigium_logs_dir(options.logs_dir) / impl_->code;
	impl_->pid = current_process_id();
	if (impl_->sweeps()) impl_->sweep_now();
}

VestigiumSink::~VestigiumSink() = default;

void VestigiumSink::write(const LogRecord& rec) {
	const std::int64_t ts = rec.epoch_ms != 0 ? rec.epoch_ms : now_ms();
	const VestigiumChannel channel = vestigium_channel_for(rec.level, impl_->capture_console);
	std::string line;
	try {
		line = format_vestigium_line(rec, ts, impl_->code, channel, impl_->pid);
	} catch (const std::length_error&) {
		std::lock_guard<std::mutex> lock(impl_->mu);
		impl_->report("format", std::make_error_code(std::errc::value_too_large));
		return;
	}

	std::lock_guard<std::mutex> lock(impl_->mu);
	impl_->sweep_if_due();
	if (!impl_->ensure_open(ts)) return;
	const std::error_code error = impl_->file.write(line);
	if (error) {
		impl_->report("write", error);
		impl_->file.close();	//次の書き込みで開き直す (途中まで書けていれば、開き直したときに改行で区切る)
		return;
	}
	impl_->failing = false;
}

const std::string& VestigiumSink::service_code() const { return impl_->code; }

const std::filesystem::path& VestigiumSink::service_dir() const { return impl_->dir; }

}
