// Domain: observability
#pragma once
//Vestigium 形式の日別ログ (<logs_dir>/<service_code>/YYYY-MM-DD.jsonl)。
//  1 行の形と置き場所の正本は Vestigium の DESIGN.md §2 (Concordia と Excubitor がこの形で読む)。仕様は spec/feature/vestigium-augur.md
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "portus/log.hpp"

namespace portus {

constexpr std::size_t kVestigiumMaxMessageBytes = 64 * 1024;	//msg が UTF-8 でこれを超えたら切り詰める
constexpr std::size_t kVestigiumKeptMessageBytes = kVestigiumMaxMessageBytes - 32;	//切り詰めたときに残す先頭のバイト数 (65504)
constexpr int kVestigiumDefaultRetentionDays = 14;
constexpr int kVestigiumMaxRetentionDays = 3650;
constexpr std::int64_t kVestigiumSweepIntervalMs = 60LL * 60 * 1000;	//保持期間の掃除の間隔 (既定)
constexpr std::int64_t kVestigiumMaxSweepIntervalMs = static_cast<std::int64_t>(kVestigiumMaxRetentionDays) * 24 * 60 * 60 * 1000;	//間隔の上限 (3650 日)

//1 行の "channel"。app は SDK 経由、stderr / stdout は標準出力・標準エラーの取り込み、llm は LLM 呼び出し専用
enum class VestigiumChannel { App, Stdout, Stderr, Llm };
const char* vestigium_channel_name(VestigiumChannel channel);

//capture_console が真なら warn・error・fatal を stderr、他を app にする (Vestigium の console 取り込みと同じ振り分け)。偽ならすべて app
VestigiumChannel vestigium_channel_for(LogLevel level, bool capture_console);

//ASCII の大文字を小文字にしてから ^[a-z0-9][a-z0-9_-]{0,63}$ を満たせば返す (Vestigium の sanitizeCode)。満たさなければ空
std::optional<std::string> normalize_vestigium_service_code(std::string_view code);

//msg を UTF-8 として整える (不正なバイト列は 1 つごとに U+FFFD)。整えた後が 65536 バイトを超えたら
//  先頭 65504 バイト (文字の途中で切れたら U+FFFD) + "…(truncated <超過分のバイト数>)" にする。
//  入力がどれだけ大きくても、作る文字列は 64KiB 程度に収まる
std::string truncate_vestigium_message(std::string_view msg);

//1 行 (末尾の改行を含む)。キー順は ts, level, service, channel, msg, pid, ctx。
//  ctx は rec.fields (オブジェクト) で、空なら "ctx" を書かない。rec.time・rec.scope は書かない
std::string format_vestigium_line(const LogRecord& rec, std::int64_t ts, std::string_view service, VestigiumChannel channel, long pid);

struct VestigiumSweepResult {
	std::size_t scanned = 0;	//日付の名前を持つファイルの数
	std::size_t removed = 0;	//消せたもの
	std::size_t kept = 0;		//残したもの (消せなかったものを含む)
};

//service_dir 直下の YYYY-MM-DD.jsonl / YYYY-MM-DD.jsonl.gz のうち、日付が (UTC の今日 0 時 - retention_days 日) より前のものを消す。
//  今日の日付で始まる名前は残す。retention_days <= 0 なら何もしない。普通のファイルだけを見る (シンボリックリンク・ディレクトリは触らない)。
//  service_dir の外 (他サービスのディレクトリ) は見ない。I/O の失敗は投げずに数えない
VestigiumSweepResult sweep_vestigium_logs(const std::filesystem::path& service_dir, int retention_days, std::int64_t now_ms);

struct VestigiumSinkOptions {
	std::string service_code;		//必須。normalize_vestigium_service_code で小文字にしたものを使う
	std::string logs_dir;			//UTF-8。空白 (ECMAScript の trim が落とす文字) だけなら環境変数 VESTIGIUM_LOGS_DIR、それも空白だけなら <cwd>/logs。どれも絶対パスにする
	int retention_days = kVestigiumDefaultRetentionDays;	//0 で掃除しない。0〜3650
	bool capture_console = true;	//vestigium_channel_for に渡す
	//保持期間の掃除の間隔 (ミリ秒)。0 で掃除しない (構築時も)。0〜kVestigiumMaxSweepIntervalMs (Vestigium の sweepIntervalMs と同じ意味)
	std::int64_t sweep_interval_ms = kVestigiumSweepIntervalMs;
};

//<logs_dir>/<service_code>/YYYY-MM-DD.jsonl (UTC の日付) へ 1 レコード 1 行で追記する。
//  - 日付は rec.epoch_ms から決める (0 なら書く時点の時刻)。日付が変わった最初の書き込みで次のファイルを開く
//  - 1 行を OS の追記 1 回で書き、バッファしない (Concordia などの追従が待たされない)。ファイルは追記専用で開くので、
//    同じファイルへ別のプロセスや同じコードの別の VestigiumSink が並行して書いても行が混ざらない
//  - 開いたファイルが改行で終わっていなければ (途中で切れた行が残っている)、次の行の前に改行を足す
//  - 開けない・書けないときは投げずに捨て、"[vestigium] write failed: <段階>: <理由>" を標準エラーへ書く。
//    失敗が続く間は 1 回だけで、書き込みが成功した後の失敗でまた書く。開けなかった・書けなかったときは次の書き込みで開き直す
//  - 構築時に 1 回、その後は sweep_interval_ms たった後の最初の書き込みで、自分の service_dir だけを sweep_vestigium_logs で掃除する
//Thread-safety: thread-safe (write / flush を内部の mutex で直列化する)。再入しない
class VestigiumSink : public LogSink {
public:
	//service_code・retention_days・sweep_interval_ms・logs_dir (UTF-8 として読めない) が不正なら std::invalid_argument
	explicit VestigiumSink(VestigiumSinkOptions options);
	~VestigiumSink() override;
	VestigiumSink(const VestigiumSink&) = delete;
	VestigiumSink& operator=(const VestigiumSink&) = delete;

	void write(const LogRecord& rec) override;	//flush は持たない (write ごとに OS へ渡すので、溜めているものが無い)

	const std::string& service_code() const;
	const std::filesystem::path& service_dir() const;	//<logs_dir>/<service_code> (絶対パス)

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

}
