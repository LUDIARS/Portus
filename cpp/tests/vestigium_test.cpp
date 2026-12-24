// Domain: observability
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "portus/id.hpp"
#include "portus/log.hpp"
#include "portus/util.hpp"
#include "portus/vestigium.hpp"
#include "scoped_env.hpp"
#include "stderr_capture.hpp"
#include "test.hpp"

using namespace portus;

namespace {

namespace fs = std::filesystem;

//UTF-8 の std::string とパスを相互に変える。C++20 以降は path::u8string() が std::u8string を返し、
//std::filesystem::u8path は非推奨なので、char8_t の列を経由する (バイト列は同じ)。
fs::path utf8_path(const std::string& text) {
	return fs::path(std::u8string(text.begin(), text.end()));
}

std::string utf8_string(const fs::path& path) {
	const std::u8string text = path.u8string();
	return std::string(text.begin(), text.end());
}

const std::string kReplacement = "\xEF\xBF\xBD";	//U+FFFD
const std::string kEllipsis = "\xE2\x80\xA6";		//U+2026

//2026-01-01T00:00:00.000Z
constexpr std::int64_t kNewYear2026 = 1767225600000;
constexpr std::int64_t kDay = 86400000;

fs::path temp_dir(const std::string& prefix) {
	return fs::temp_directory_path() / utf8_path(prefix + uuidv4());
}

std::vector<std::string> read_lines(const fs::path& file) {
	std::vector<std::string> lines;
	std::ifstream in(file, std::ios::binary);
	std::string line;
	while (std::getline(in, line)) lines.push_back(line);
	return lines;
}

std::vector<std::string> read_all_lines(const fs::path& dir) {
	std::vector<std::string> lines;
	std::error_code error;
	for (const auto& entry : fs::directory_iterator(dir, error)) {
		for (std::string& line : read_lines(entry.path())) lines.push_back(std::move(line));
	}
	return lines;
}

void touch(const fs::path& file) { std::ofstream(file, std::ios::binary) << "{}\n"; }

std::string repeat(const std::string& unit, std::size_t count) {
	std::string out;
	for (std::size_t i = 0; i < count; ++i) out += unit;
	return out;
}

std::size_t count_of(const std::string& text, const std::string& needle) {
	std::size_t count = 0;
	for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) ++count;
	return count;
}

VestigiumSinkOptions options_at(const fs::path& logs_dir) {
	VestigiumSinkOptions options;
	options.service_code = "ae";
	options.logs_dir = utf8_string(logs_dir);
	options.retention_days = 0;
	return options;
}

LogRecord record_at(std::int64_t epoch_ms, const std::string& msg) {
	LogRecord rec;
	rec.epoch_ms = epoch_ms;
	rec.msg = msg;
	return rec;
}

}

TEST(vestigium_service_code, "Vestigium: サービスコードを小文字にしてから ^[a-z0-9][a-z0-9_-]{0,63}$ で検査する") {
	CHECK(normalize_vestigium_service_code("ae") == std::optional<std::string>("ae"));
	CHECK(normalize_vestigium_service_code("AE") == std::optional<std::string>("ae"));
	CHECK(normalize_vestigium_service_code("cernere-backend_dev") == std::optional<std::string>("cernere-backend_dev"));
	CHECK(normalize_vestigium_service_code("0x") == std::optional<std::string>("0x"));
	CHECK(normalize_vestigium_service_code(std::string(64, 'a')) == std::optional<std::string>(std::string(64, 'a')));
	CHECK(!normalize_vestigium_service_code(std::string(65, 'a')));
	CHECK(!normalize_vestigium_service_code(""));
	CHECK(!normalize_vestigium_service_code("-ae"));
	CHECK(!normalize_vestigium_service_code("_ae"));
	CHECK(!normalize_vestigium_service_code("a e"));
	CHECK(!normalize_vestigium_service_code("../ae"));
	CHECK(!normalize_vestigium_service_code("ae/x"));
	CHECK(!normalize_vestigium_service_code("ae\\x"));
	CHECK(!normalize_vestigium_service_code("あ"));
}

TEST(vestigium_truncate, "Vestigium: msg は UTF-8 で 65536 バイトを超えたら先頭 65504 バイト + …(truncated N) にする") {
	CHECK_EQ(truncate_vestigium_message("boot complete"), "boot complete");
	CHECK_EQ(truncate_vestigium_message(""), "");

	const std::string exact(kVestigiumMaxMessageBytes, 'a');
	CHECK_EQ(truncate_vestigium_message(exact), exact);

	const std::string over(kVestigiumMaxMessageBytes + 1, 'a');
	CHECK_EQ(truncate_vestigium_message(over), std::string(65504, 'a') + kEllipsis + "(truncated 33)");

	//65504 バイト目が「あ」(3 バイト) の途中: 切れた文字は U+FFFD 1 つ
	const std::string a = "\xE3\x81\x82";
	const std::string cut = std::string(65503, 'a') + a + std::string(100, 'b');
	CHECK_EQ(truncate_vestigium_message(cut), std::string(65503, 'a') + kReplacement + kEllipsis + "(truncated 102)");

	//ちょうど 65504 バイト目で文字が終わるなら、その文字は残る
	const std::string fit = std::string(65501, 'a') + a + std::string(100, 'b');
	CHECK_EQ(truncate_vestigium_message(fit), std::string(65501, 'a') + a + kEllipsis + "(truncated 100)");

	//4 バイトの文字の途中
	const std::string smile = "\xF0\x9F\x98\x80";
	const std::string emoji = std::string(65502, 'a') + smile + std::string(100, 'z');
	CHECK_EQ(truncate_vestigium_message(emoji), std::string(65502, 'a') + kReplacement + kEllipsis + "(truncated 102)");
}

TEST(vestigium_utf8, "Vestigium: 不正な UTF-8 は WHATWG の復号と同じく U+FFFD にしてから長さを数える") {
	CHECK_EQ(truncate_vestigium_message(std::string("a\xFF") + "b"), "a" + kReplacement + "b");
	CHECK_EQ(truncate_vestigium_message(std::string("\xE3\x81") + "a"), kReplacement + "a");	//途中で切れた並びは 1 つ
	CHECK_EQ(truncate_vestigium_message("\xF0\x80\x80"), repeat(kReplacement, 3));	//F0 の次は 90〜BF
	CHECK_EQ(truncate_vestigium_message("\xC0\x80"), repeat(kReplacement, 2));		//冗長な表現
	CHECK_EQ(truncate_vestigium_message("\xED\xA0\x80"), repeat(kReplacement, 3));	//サロゲート
	CHECK_EQ(truncate_vestigium_message("\xF4\x90\x80\x80"), repeat(kReplacement, 4));	//U+10FFFF 超
	CHECK_EQ(truncate_vestigium_message("\xF0\x9F\x98\x80"), "\xF0\x9F\x98\x80");
	CHECK_EQ(truncate_vestigium_message("\xE6\x97\xA5\xE6\x9C\xAC"), "\xE6\x97\xA5\xE6\x9C\xAC");

	//置き換えで伸びた長さで切り詰めを判定する: 0xFF 65536 個は U+FFFD 65536 個 (196608 バイト) として扱う
	const std::string invalid(kVestigiumMaxMessageBytes, '\xFF');
	CHECK_EQ(truncate_vestigium_message(invalid), repeat(kReplacement, 21835) + kEllipsis + "(truncated 131104)");
}

TEST(vestigium_format, "Vestigium: 1 行のキー順と値 (ts, level, service, channel, msg, pid, ctx)") {
	LogRecord rec;
	rec.time = "ignored";
	rec.scope = "app.http";
	rec.level = LogLevel::Warn;
	rec.msg = "boot\ncomplete";
	rec.fields = Json::object({ { "req_id", "abc" } });
	CHECK_EQ(format_vestigium_line(rec, 1779843000123, "ae", VestigiumChannel::Stderr, 12345),
		"{\"ts\":1779843000123,\"level\":\"warn\",\"service\":\"ae\",\"channel\":\"stderr\",\"msg\":\"boot\\ncomplete\",\"pid\":12345,\"ctx\":{\"req_id\":\"abc\"}}\n");

	//fields が空なら ctx を書かない (runtime.md §7.6 の例と同じ行)
	rec.level = LogLevel::Info;
	rec.msg = "[aedilis] listening on http://localhost:17502";
	rec.fields = Json::object();
	CHECK_EQ(format_vestigium_line(rec, 1765328523456, "ae", VestigiumChannel::App, 12345),
		"{\"ts\":1765328523456,\"level\":\"info\",\"service\":\"ae\",\"channel\":\"app\",\"msg\":\"[aedilis] listening on http://localhost:17502\",\"pid\":12345}\n");

	rec.fields = Json();
	const std::string line = format_vestigium_line(rec, 1, "ae", VestigiumChannel::Llm, 1);
	CHECK_EQ(line.find("\"ctx\""), std::string::npos);
	CHECK_EQ(Json::parse(line).at("channel").as_string(), "llm");

	//長い msg も 1 行に収まり、JSON として読める
	rec.msg = std::string(kVestigiumMaxMessageBytes * 2, 'x');
	const std::string long_line = format_vestigium_line(rec, 1, "ae", VestigiumChannel::App, 1);
	CHECK_EQ(long_line.find('\n'), long_line.size() - 1);
	CHECK(Json::parse(long_line).at("msg").as_string().size() < kVestigiumMaxMessageBytes);
}

TEST(vestigium_levels_channels, "Vestigium: trace / fatal の段階と、console 取り込み時の stderr の振り分け") {
	CHECK_EQ(std::string(level_name(LogLevel::Trace)), "trace");
	CHECK_EQ(std::string(level_name(LogLevel::Fatal)), "fatal");
	CHECK(parse_level("TRACE", LogLevel::Info) == LogLevel::Trace);
	CHECK(parse_level("fatal", LogLevel::Info) == LogLevel::Fatal);
	CHECK(parse_level("verbose", LogLevel::Info) == LogLevel::Info);
	CHECK(LogLevel::Trace < LogLevel::Debug && LogLevel::Error < LogLevel::Fatal);

	CHECK(vestigium_channel_for(LogLevel::Trace, true) == VestigiumChannel::App);
	CHECK(vestigium_channel_for(LogLevel::Debug, true) == VestigiumChannel::App);
	CHECK(vestigium_channel_for(LogLevel::Info, true) == VestigiumChannel::App);
	CHECK(vestigium_channel_for(LogLevel::Warn, true) == VestigiumChannel::Stderr);
	CHECK(vestigium_channel_for(LogLevel::Error, true) == VestigiumChannel::Stderr);
	CHECK(vestigium_channel_for(LogLevel::Fatal, true) == VestigiumChannel::Stderr);
	CHECK(vestigium_channel_for(LogLevel::Error, false) == VestigiumChannel::App);

	CHECK_EQ(std::string(vestigium_channel_name(VestigiumChannel::Stdout)), "stdout");
	CHECK_EQ(std::string(vestigium_channel_name(VestigiumChannel::Stderr)), "stderr");

	LogRecord rec;
	rec.time = "2026-01-02T03:04:05.678Z";
	rec.level = LogLevel::Fatal;
	CHECK(format_pretty(rec).find(" FATAL [") != std::string::npos);
}

TEST(vestigium_sink_files, "Vestigium: <logs_dir>/<code>/YYYY-MM-DD.jsonl へ UTC の日付で書き分ける (日本語のパス)") {
	const fs::path root = temp_dir("portus-vestigium-ログ-");
	{
		VestigiumSinkOptions options;
		options.service_code = "AE";
		options.logs_dir = utf8_string(root);
		options.retention_days = 0;
		VestigiumSink sink(options);
		CHECK_EQ(sink.service_code(), "ae");

		LogRecord before;
		before.epoch_ms = kNewYear2026 - 1;	//2025-12-31T23:59:59.999Z
		before.level = LogLevel::Info;
		before.msg = "大晦日";
		LogRecord after;
		after.epoch_ms = kNewYear2026;
		after.level = LogLevel::Error;
		after.msg = "元日";
		after.fields = Json::object({ { "n", 1 } });
		sink.write(before);
		sink.write(after);
		CHECK(fs::equivalent(sink.service_dir(), root / "ae"));
	}

	const auto old_day = read_lines(root / "ae" / "2025-12-31.jsonl");
	CHECK_EQ(old_day.size(), 1u);
	if (old_day.size() == 1) {
		const Json line = Json::parse(old_day[0]);
		CHECK_EQ(line.at("ts").as_number(), static_cast<double>(kNewYear2026 - 1));
		CHECK_EQ(line.at("level").as_string(), "info");
		CHECK_EQ(line.at("service").as_string(), "ae");
		CHECK_EQ(line.at("channel").as_string(), "app");
		CHECK_EQ(line.at("msg").as_string(), "大晦日");
		CHECK(line.at("pid").as_number() > 0);
		CHECK(line.find("ctx") == nullptr);
	}
	const auto new_day = read_lines(root / "ae" / "2026-01-01.jsonl");
	CHECK_EQ(new_day.size(), 1u);
	if (new_day.size() == 1) {
		const Json line = Json::parse(new_day[0]);
		CHECK_EQ(line.at("level").as_string(), "error");
		CHECK_EQ(line.at("channel").as_string(), "stderr");
		CHECK_EQ(line.at("ctx").at("n").as_number(), 1);
	}
	fs::remove_all(root);
}

TEST(vestigium_logger, "Vestigium: Logger の trace / fatal と秘匿キーのマスクがそのまま届く") {
	const fs::path root = temp_dir("portus-vestigium-logger-");
	{
		VestigiumSinkOptions options;
		options.service_code = "ae";
		options.logs_dir = utf8_string(root);
		options.retention_days = 0;
		auto sink = std::make_shared<VestigiumSink>(options);
		Logger log("ae", LogLevel::Trace, { sink });
		log.trace("t");
		log.child("http").fatal("f", Json::object({ { "token", "secret" }, { "status", 500 } }));
	}
	const auto lines = read_all_lines(root / "ae");
	CHECK_EQ(lines.size(), 2u);
	if (lines.size() == 2) {
		const Json trace = Json::parse(lines[0]);
		CHECK_EQ(trace.at("level").as_string(), "trace");
		CHECK_EQ(trace.at("channel").as_string(), "app");
		CHECK(trace.at("ts").as_number() > static_cast<double>(kNewYear2026));
		const Json fatal = Json::parse(lines[1]);
		CHECK_EQ(fatal.at("level").as_string(), "fatal");
		CHECK_EQ(fatal.at("channel").as_string(), "stderr");
		CHECK_EQ(fatal.at("ctx").at("token").as_string(), "[REDACTED]");
		CHECK_EQ(fatal.at("ctx").at("status").as_number(), 500);
		CHECK(fatal.find("scope") == nullptr);
	}
	fs::remove_all(root);
}

TEST(vestigium_sweep, "Vestigium: 保持期間を過ぎた日付のファイルだけを、そのサービスのディレクトリから消す") {
	const fs::path root = temp_dir("portus-vestigium-sweep-");
	const fs::path service = root / "ae";
	const fs::path other = root / "other";
	fs::create_directories(service);
	fs::create_directories(other);
	touch(service / "2026-01-20.jsonl");		//今日
	touch(service / "2026-01-20.jsonl.gz");		//今日で始まる名前は残す
	touch(service / "2026-01-06.jsonl");		//境目 (今日 - 14 日) は残す
	touch(service / "2026-01-05.jsonl");		//消す
	touch(service / "2025-12-01.jsonl.gz");		//消す
	touch(service / "2025-13-01.jsonl");		//Date.UTC と同じく 2026-01-01 に繰り上げて消す
	touch(service / "2026-01-50.jsonl");		//2026-02-19 (未来) なので残す
	touch(service / "2026-00-10.jsonl");		//月 0 は日付の名前ではない
	touch(service / "2026-01-01.log");
	touch(service / "notes.txt");
	fs::create_directories(service / "2025-01-01.jsonl");	//ディレクトリは触らない
	touch(other / "2025-01-01.jsonl");			//他サービスのログは触らない

	const std::int64_t now = kNewYear2026 + 19 * kDay + 12 * 3600000;	//2026-01-20T12:00:00Z
	const VestigiumSweepResult result = sweep_vestigium_logs(service, 14, now);
	CHECK_EQ(result.scanned, 7u);
	CHECK_EQ(result.removed, 3u);
	CHECK_EQ(result.kept, 4u);
	CHECK(fs::exists(service / "2026-01-20.jsonl"));
	CHECK(fs::exists(service / "2026-01-20.jsonl.gz"));
	CHECK(fs::exists(service / "2026-01-06.jsonl"));
	CHECK(!fs::exists(service / "2026-01-05.jsonl"));
	CHECK(!fs::exists(service / "2025-12-01.jsonl.gz"));
	CHECK(!fs::exists(service / "2025-13-01.jsonl"));
	CHECK(fs::exists(service / "2026-01-50.jsonl"));
	CHECK(fs::exists(service / "2026-00-10.jsonl"));
	CHECK(fs::exists(service / "2026-01-01.log"));
	CHECK(fs::exists(service / "notes.txt"));
	CHECK(fs::is_directory(service / "2025-01-01.jsonl"));
	CHECK(fs::exists(other / "2025-01-01.jsonl"));

	//保持日数 0 は掃除しない
	const VestigiumSweepResult disabled = sweep_vestigium_logs(service, 0, now + 365 * kDay);
	CHECK_EQ(disabled.scanned, 0u);
	CHECK(fs::exists(service / "2026-01-06.jsonl"));

	//無いディレクトリでも投げない
	CHECK_EQ(sweep_vestigium_logs(root / "missing", 14, now).scanned, 0u);
	fs::remove_all(root);
}

TEST(vestigium_sink_sweeps_own_dir, "Vestigium: 出力先は構築時に自分のディレクトリだけを掃除する (Node 版と違い他サービスは消さない)") {
	const fs::path root = temp_dir("portus-vestigium-own-");
	fs::create_directories(root / "ae");
	fs::create_directories(root / "other");
	touch(root / "ae" / "2000-01-01.jsonl");
	touch(root / "other" / "2000-01-01.jsonl");
	{
		VestigiumSinkOptions options;
		options.service_code = "ae";
		options.logs_dir = utf8_string(root);
		VestigiumSink sink(options);
	}
	CHECK(!fs::exists(root / "ae" / "2000-01-01.jsonl"));
	CHECK(fs::exists(root / "other" / "2000-01-01.jsonl"));
	fs::remove_all(root);
}

TEST(vestigium_unwritable, "Vestigium: 書けない置き場所でも投げずに捨てる") {
	const fs::path blocker = fs::temp_directory_path() / ("portus-vestigium-file-" + uuidv4());
	std::ofstream(blocker, std::ios::binary) << "x";
	{
		VestigiumSinkOptions options;
		options.service_code = "ae";
		options.logs_dir = utf8_string(blocker / "x");
		VestigiumSink sink(options);
		LogRecord rec;
		rec.epoch_ms = kNewYear2026;
		rec.msg = "lost";
		sink.write(rec);
		sink.write(rec);	//2 回目も投げない (通知の回数は vestigium_recovers で確かめる)
	}
	std::error_code error;
	CHECK(!fs::exists(blocker / "x", error));
	CHECK(fs::is_regular_file(blocker));
	fs::remove(blocker);
}

TEST(vestigium_invalid_options, "Vestigium: 不正なサービスコード・保持日数・掃除の間隔は構築時に std::invalid_argument") {
	VestigiumSinkOptions options;
	options.logs_dir = utf8_string(fs::temp_directory_path());
	options.retention_days = 0;
	options.service_code = "";
	CHECK_THROWS(VestigiumSink(options));
	options.service_code = "../ae";
	CHECK_THROWS(VestigiumSink(options));
	options.service_code = "ae";
	options.retention_days = -1;
	CHECK_THROWS(VestigiumSink(options));
	options.retention_days = kVestigiumMaxRetentionDays + 1;
	CHECK_THROWS(VestigiumSink(options));
	options.retention_days = 0;
	options.sweep_interval_ms = -1;
	CHECK_THROWS(VestigiumSink(options));
	options.sweep_interval_ms = kVestigiumMaxSweepIntervalMs + 1;
	CHECK_THROWS(VestigiumSink(options));
	options.sweep_interval_ms = kVestigiumMaxSweepIntervalMs;
	options.retention_days = kVestigiumMaxRetentionDays;
	options.logs_dir = utf8_string(fs::temp_directory_path() / ("portus-vestigium-unused-" + uuidv4()));
	VestigiumSink accepted(options);	//書かなければディレクトリも作らない
	CHECK(!fs::exists(accepted.service_dir()));
#ifdef _WIN32
	options.logs_dir = "\xFF";	//UTF-8 として読めない
	CHECK_THROWS(VestigiumSink(options));
#endif
	LoggerOptions logger;
	logger.vestigium_service_code = "a/b";
	CHECK_THROWS(create_logger(logger));
}

TEST(vestigium_env_dir, "Vestigium: 置き場所は logs_dir → VESTIGIUM_LOGS_DIR (日本語可) → <cwd>/logs の順") {
	const fs::path root = temp_dir("portus-vestigium-環境-");
	testing::ScopedEnv env("VESTIGIUM_LOGS_DIR", utf8_string(root));
	{
		LoggerOptions options;
		options.async = false;
		options.vestigium_service_code = "ae";
		Logger log = create_logger(options);
		log.info("from env");
	}
	const auto lines = read_all_lines(root / "ae");
	CHECK_EQ(lines.size(), 1u);
	if (lines.size() == 1) CHECK_EQ(Json::parse(lines[0]).at("msg").as_string(), "from env");

	//logs_dir を指定すれば環境変数より優先する
	VestigiumSinkOptions explicit_options;
	explicit_options.service_code = "ae";
	explicit_options.logs_dir = utf8_string(root / "explicit");
	explicit_options.retention_days = 0;
	CHECK(VestigiumSink(explicit_options).service_dir() == (root / "explicit" / "ae").lexically_normal());

	{
		testing::ScopedEnv blank("VESTIGIUM_LOGS_DIR", " \t");
		VestigiumSinkOptions fallback;
		fallback.service_code = "ae";
		fallback.retention_days = 0;
		CHECK(VestigiumSink(fallback).service_dir() == (fs::current_path() / "logs" / "ae").lexically_normal());
	}
	fs::remove_all(root);
}

TEST(vestigium_ecmascript_blank, "Vestigium: 置き場所の「空白だけ」は JavaScript の trim と同じ空白 (U+00A0・U+3000・U+FEFF・U+2028 など) で判定する") {
	const fs::path fallback = (fs::current_path() / "logs" / "ae").lexically_normal();
	//NBSP・LS・ZWNBSP (BOM)・全角空白・EN QUAD〜HAIR SPACE の端・NNBSP・MMSP・OGHAM SPACE MARK は trim で消える
	const std::string blank = "\xC2\xA0\xE2\x80\xA8\xE2\x80\xA9\xEF\xBB\xBF\xE3\x80\x80\xE2\x80\x80\xE2\x80\x8A\xE2\x80\xAF\xE2\x81\x9F\xE1\x9A\x80 \t\r\n\v\f";
	testing::ScopedEnv env("VESTIGIUM_LOGS_DIR", blank);
	VestigiumSinkOptions options;
	options.service_code = "ae";
	options.retention_days = 0;
	CHECK(VestigiumSink(options).service_dir() == fallback);	//環境変数も空白だけ
	options.logs_dir = "\xE3\x80\x80";	//全角空白だけの指定は、指定が無いのと同じ
	CHECK(VestigiumSink(options).service_dir() == fallback);
	options.logs_dir = blank;
	CHECK(VestigiumSink(options).service_dir() == fallback);

	//U+0085 (NEL) と U+180E は JavaScript の trim で消えないので、その名前のディレクトリになる
	options.logs_dir = "\xC2\x85";
	CHECK(VestigiumSink(options).service_dir() == (fs::current_path() / utf8_path("\xC2\x85") / "ae").lexically_normal());
	options.logs_dir = "\xE1\xA0\x8E";
	CHECK(VestigiumSink(options).service_dir() == (fs::current_path() / utf8_path("\xE1\xA0\x8E") / "ae").lexically_normal());
	options.logs_dir = "";
	{
		testing::ScopedEnv named("VESTIGIUM_LOGS_DIR", "\xC2\x85");
		CHECK(VestigiumSink(options).service_dir() == (fs::current_path() / utf8_path("\xC2\x85") / "ae").lexically_normal());
	}
}

TEST(vestigium_recovers, "Vestigium: 失敗の通知は失敗が続く間 1 回だけ。書けるようになれば次の書き込みで開き直し、その後の失敗はまた通知する") {
	const fs::path root = temp_dir("portus-vestigium-recover-");
	const fs::path blocker = root / "blocker";
	fs::create_directories(root);
	std::ofstream(blocker, std::ios::binary) << "x";	//ファイルでふさいで、ディレクトリを作れなくする
	VestigiumSink sink(options_at(blocker / "logs"));
	const fs::path service = sink.service_dir();
	const fs::path second_file = service / "2026-01-02.jsonl";

	std::string notices;
	bool captured = false;
	{
		testing::StderrCapture capture;
		captured = capture.active();
		sink.write(record_at(kNewYear2026, "lost"));	//mkdir の失敗を通知する
		sink.write(record_at(kNewYear2026, "lost"));	//続く失敗は通知しない
		fs::remove(blocker);
		sink.write(record_at(kNewYear2026, "day1"));	//作れるようになったので開き直して書く
		fs::create_directories(second_file);			//次の日のファイルをディレクトリでふさぐ
		sink.write(record_at(kNewYear2026 + kDay, "lost"));	//成功を挟んだので open の失敗をまた通知する
		sink.write(record_at(kNewYear2026 + kDay, "lost"));
		fs::remove(second_file);
		sink.write(record_at(kNewYear2026 + kDay, "day2"));
		notices = capture.stop();
	}
	CHECK(captured);
	CHECK_EQ(count_of(notices, "[vestigium] write failed: "), 2u);
	CHECK(notices.find("[vestigium] write failed: mkdir: ") != std::string::npos);
	CHECK(notices.find("[vestigium] write failed: open: ") != std::string::npos);
	CHECK(notices.find("[vestigium] write failed: mkdir: ") < notices.find("[vestigium] write failed: open: "));

	const auto first = read_lines(service / "2026-01-01.jsonl");
	CHECK_EQ(first.size(), 1u);
	if (first.size() == 1) CHECK_EQ(Json::parse(first[0]).at("msg").as_string(), "day1");
	const auto second = read_lines(second_file);
	CHECK_EQ(second.size(), 1u);
	if (second.size() == 1) CHECK_EQ(Json::parse(second[0]).at("msg").as_string(), "day2");
	fs::remove_all(root);
}

TEST(vestigium_epoch_fallback, "Vestigium: epoch_ms が 0 のレコードは書く時点の時刻を ts とファイルの日付 (UTC) に使う") {
	const fs::path root = temp_dir("portus-vestigium-now-");
	const std::int64_t before = now_ms();
	{
		VestigiumSink sink(options_at(root));
		sink.write(record_at(0, "now"));
	}
	const std::int64_t after = now_ms();
	//UTC の 0 時をまたいだときは後の日付のファイルになる
	const fs::path early = root / "ae" / (iso_time(before).substr(0, 10) + ".jsonl");
	const fs::path late = root / "ae" / (iso_time(after).substr(0, 10) + ".jsonl");
	const auto lines = read_lines(fs::exists(early) ? early : late);
	CHECK_EQ(lines.size(), 1u);
	if (lines.size() == 1) {
		const double ts = Json::parse(lines[0]).at("ts").as_number();
		CHECK(ts >= static_cast<double>(before));
		CHECK(ts <= static_cast<double>(after));
	}
	fs::remove_all(root);
}

TEST(vestigium_sweep_interval, "Vestigium: 掃除の間隔がたった後の最初の書き込みで掃除し直す。間隔 0 なら構築時も掃除しない") {
	const fs::path root = temp_dir("portus-vestigium-interval-");
	const fs::path service = root / "ae";
	const fs::path old_file = service / "2000-01-01.jsonl";
	fs::create_directories(service);
	VestigiumSinkOptions options = options_at(root);
	options.retention_days = 14;

	//間隔 0: 構築時も書き込み時も掃除しない (Vestigium の sweepIntervalMs: 0 と同じ)
	touch(old_file);
	{
		options.sweep_interval_ms = 0;
		VestigiumSink sink(options);
		sink.write(record_at(0, "no sweep"));
	}
	CHECK(fs::exists(old_file));

	//既定の間隔 (1 時間): 構築時に掃除し、その後に置いたファイルは間隔がたつまで残る
	{
		options.sweep_interval_ms = kVestigiumSweepIntervalMs;
		VestigiumSink sink(options);
		CHECK(!fs::exists(old_file));
		touch(old_file);
		sink.write(record_at(0, "not due"));
		CHECK(fs::exists(old_file));
	}

	//間隔 1 ミリ秒: 間隔がたった後の書き込みで掃除し直す
	{
		options.sweep_interval_ms = 1;
		VestigiumSink sink(options);
		CHECK(!fs::exists(old_file));
		touch(old_file);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		sink.write(record_at(0, "due"));
		CHECK(!fs::exists(old_file));
	}
	fs::remove_all(root);
}

TEST(vestigium_torn_line, "Vestigium: 改行で終わっていないファイルへは改行を足してから書く (途中で切れた行に次の行をつなげない)") {
	const fs::path root = temp_dir("portus-vestigium-torn-");
	const fs::path file = root / "ae" / "2026-01-01.jsonl";
	fs::create_directories(file.parent_path());
	const std::string torn = "{\"ts\":2,\"msg\":\"cut";
	std::ofstream(file, std::ios::binary) << "{\"ts\":1}\n" << torn;
	{
		VestigiumSink sink(options_at(root));
		sink.write(record_at(kNewYear2026, "after"));
		sink.write(record_at(kNewYear2026, "again"));	//区切りの改行は 1 回だけ
	}
	{
		VestigiumSink sink(options_at(root));	//改行で終わっているファイルには足さない
		sink.write(record_at(kNewYear2026, "reopened"));
	}
	const auto lines = read_lines(file);
	CHECK_EQ(lines.size(), 5u);
	if (lines.size() == 5) {
		CHECK_EQ(lines[1], torn);
		CHECK_EQ(Json::parse(lines[2]).at("msg").as_string(), "after");
		CHECK_EQ(Json::parse(lines[3]).at("msg").as_string(), "again");
		CHECK_EQ(Json::parse(lines[4]).at("msg").as_string(), "reopened");
	}
	fs::remove_all(root);
}

TEST(vestigium_concurrent_writers, "Vestigium: 同じファイルへ 2 つの出力先が並行して長い行を書いても、行が混ざらない (OS の追記 1 回で書く)") {
	const fs::path root = temp_dir("portus-vestigium-concurrent-");
	VestigiumSink first(options_at(root));
	VestigiumSink second(options_at(root));
	constexpr int kLines = 200;
	//stdio の既定のバッファ (4KiB) より長い行。バッファを通すと 1 行が複数の write に割れる
	LogRecord a = record_at(kNewYear2026, std::string(20000, 'a'));
	a.fields = Json::object({ { "writer", "a" } });
	LogRecord b = record_at(kNewYear2026, std::string(20000, 'b'));
	b.fields = Json::object({ { "writer", "b" } });

	//開くところは並行させない (他の書き手の書き込み中に開くと区切りの空行が入りうる。読む側は空行を読み飛ばす)
	first.write(a);
	second.write(b);
	std::thread writer_a([&] {
		for (int i = 0; i < kLines; ++i) first.write(a);
	});
	std::thread writer_b([&] {
		for (int i = 0; i < kLines; ++i) second.write(b);
	});
	writer_a.join();
	writer_b.join();

	std::size_t count_a = 0;
	std::size_t count_b = 0;
	std::size_t broken = 0;
	for (const std::string& line : read_lines(root / "ae" / "2026-01-01.jsonl")) {
		try {
			const Json value = Json::parse(line);
			const std::string& msg = value.at("msg").as_string();
			const std::string& writer = value.at("ctx").at("writer").as_string();
			if (writer == "a" && msg == a.msg) ++count_a;
			else if (writer == "b" && msg == b.msg) ++count_b;
			else ++broken;
		} catch (...) {
			++broken;
		}
	}
	CHECK_EQ(broken, 0u);
	CHECK_EQ(count_a, static_cast<std::size_t>(kLines + 1));
	CHECK_EQ(count_b, static_cast<std::size_t>(kLines + 1));
	fs::remove_all(root);
}
