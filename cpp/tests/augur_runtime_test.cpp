// Domain: observability
//Portus が公開する Augur の C++ 実行時 (augur/contract_runtime.hpp、Actio と同じ版 3) の確認。
//  この TU は libportus と同じ C++23 で読む (CMakeLists の portus_tests_cxx23)。ヘッダの inline 関数は標準の版で本体が変わるので、
//  同じ実行ファイルの中で版を混ぜると定義が 2 つになる。C++17 で読めることは augur_cxx17_check.cpp (リンクしない) で確かめる
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "augur/contract_runtime.hpp"
#include "portus/id.hpp"
#include "portus/keyset.hpp"
#include "scoped_env.hpp"
#include "test.hpp"

namespace {

namespace fs = std::filesystem;

//2026-01-02T03:04:05.678Z
constexpr std::int64_t kObservedAt = 1767323045678;
constexpr std::int64_t kNewYear2026 = 1767225600000;
constexpr std::int64_t kDay = 86400000;
constexpr std::int64_t kHour = 3600000;

//Augur は VESTIGIUM_LOGS_DIR を narrow の getenv で読むので、ASCII だけのパスを使う
fs::path temp_dir() { return fs::temp_directory_path() / ("portus-augur-" + portus::uuidv4()); }

//パスを UTF-8 の std::string にする (C++20 以降の u8string は std::u8string を返す)
std::string utf8(const fs::path& path) {
	const auto text = path.u8string();
	return std::string(text.begin(), text.end());
}

std::vector<std::string> read_lines(const fs::path& file) {
	std::vector<std::string> lines;
	std::ifstream in(file, std::ios::binary);
	std::string line;
	while (std::getline(in, line)) lines.push_back(line);
	return lines;
}

class ClockOverride {
public:
	explicit ClockOverride(std::int64_t epoch_ms) { augur::testing::now_override().store(epoch_ms); }
	~ClockOverride() { augur::testing::now_override().store(-1); }
	ClockOverride(const ClockOverride&) = delete;
	ClockOverride& operator=(const ClockOverride&) = delete;
};

class RandomOverride {
public:
	explicit RandomOverride(double draw) { augur::testing::random_override().store(draw); }
	~RandomOverride() { augur::testing::random_override().store(-1.0); }
	RandomOverride(const RandomOverride&) = delete;
	RandomOverride& operator=(const RandomOverride&) = delete;
};

//両方の時計の現在値の差で変換する (clock_cast を使わない書き方。ミリ秒の精度で足りる)
void set_mtime(const fs::path& file, std::int64_t epoch_ms) {
	using namespace std::chrono;
	const system_clock::time_point target(duration_cast<system_clock::duration>(milliseconds(epoch_ms)));
	const auto delta = duration_cast<fs::file_time_type::duration>(target - system_clock::now());
	fs::last_write_time(file, fs::file_time_type::clock::now() + delta);
}

std::string observed_line(const std::string& message, const std::string& contract, const std::string& id, const std::string& phase,
	const std::string& reason = "") {
	std::string line = "{\"time\":\"2026-01-02T03:04:05.678Z\",\"msg\":\"" + message + "\",\"ctx\":{\"contract\":\"" + contract + "\",\"id\":\"" + id
		+ "\",\"where\":\"tests/augur_runtime_test.cpp\",\"observed_at\":\"2026-01-02T03:04:05.678Z\",\"phase\":\"" + phase + "\"";
	if (!reason.empty()) line += ",\"reason\":\"" + reason + "\"";
	return line + "}}";
}

}

TEST(augur_runtime_version, "Augur: 公開ヘッダは Actio と同じ版 3 (ContractSpec に標本抽出の sample がある)") {
	const augur::ContractSpec spec{ "C-T0", "t0", "tests/augur_runtime_test.cpp" };
	CHECK_EQ(spec.sample, 1.0);
	CHECK(augur::detail::day_key(kNewYear2026 - 9 * kHour) == "2026-01-01");	//JST の 0 時
	CHECK(augur::detail::day_key(kNewYear2026 - 9 * kHour - 1) == "2025-12-31");
}

TEST(augur_runtime_lines, "Augur: 観測・違反・述語の例外を contracts.jsonl に Node 版と同じ形で書く") {
	const fs::path dir = temp_dir();
	{
		testing::ScopedEnv logs("VESTIGIUM_LOGS_DIR", utf8(dir));
		const ClockOverride clock(kObservedAt);
		auto doubled = augur::contract([](int value) { return value * 2; },
			augur::ContractSpec{ "C-T1", "t1", "tests/augur_runtime_test.cpp" },
			[](int value) { return value >= 0 ? augur::pass() : augur::fail("negative input"); },
			[](int result, int) { return result % 2 == 0; });
		CHECK_EQ(doubled(3), 6);
		CHECK_EQ(doubled(-1), -2);	//事前条件の違反: 違反の行だけ (成功の行は書かない)。結果は変えない

		auto throwing = augur::contract([](int value) { return value; },
			augur::ContractSpec{ "C-T2", "t2", "tests/augur_runtime_test.cpp" },
			[](int) -> bool { throw std::runtime_error("boom"); });
		CHECK_EQ(throwing(1), 1);
	}
	const auto lines = read_lines(dir / "contracts.jsonl");
	CHECK_EQ(lines.size(), 4u);
	if (lines.size() == 4) {
		CHECK_EQ(lines[0], observed_line("contract observed", "C-T1", "t1", "ok"));
		CHECK_EQ(lines[1], observed_line("contract violated", "C-T1", "t1", "pre", "negative input"));
		CHECK_EQ(lines[2], observed_line("contract predicate threw", "C-T2", "t2", "pre", "pre predicate threw"));
		CHECK_EQ(lines[3], observed_line("contract observed", "C-T2", "t2", "ok"));
	}
	fs::remove_all(dir);
}

TEST(augur_runtime_sampling, "Augur: sample は成功の観測だけを間引き、違反は必ず書く") {
	const fs::path dir = temp_dir();
	{
		testing::ScopedEnv logs("VESTIGIUM_LOGS_DIR", utf8(dir));
		const ClockOverride clock(kObservedAt);
		auto sampled = augur::contract([](int value) { return value; },
			augur::ContractSpec{ "C-T3", "t3", "tests/augur_runtime_test.cpp", 0.5 },
			[](int value) { return value >= 0; });
		{
			const RandomOverride draw(0.7);
			CHECK_EQ(sampled(1), 1);	//標本に入らない
			CHECK_EQ(sampled(-1), -1);	//違反は標本抽出に関係なく書く
		}
		{
			const RandomOverride draw(0.2);
			CHECK_EQ(sampled(2), 2);
		}
	}
	const auto lines = read_lines(dir / "contracts.jsonl");
	CHECK_EQ(lines.size(), 2u);
	if (lines.size() == 2) {
		CHECK_EQ(lines[0], observed_line("contract violated", "C-T3", "t3", "pre", "predicate failed"));
		CHECK_EQ(lines[1], observed_line("contract observed", "C-T3", "t3", "ok"));
	}
	fs::remove_all(dir);
}

TEST(augur_runtime_rotation, "Augur: JST の日付が変わったら前日分を archive/contracts-YYYY-MM-DD.jsonl へ移し、保持日数を過ぎた退避を消す") {
	const fs::path dir = temp_dir();
	const fs::path archive = dir / "archive";
	fs::create_directories(archive);
	std::ofstream(dir / "contracts.jsonl", std::ios::binary) << "old\n";
	set_mtime(dir / "contracts.jsonl", kNewYear2026 + kDay + 3 * kHour);	//2026-01-02 12:00 JST
	std::ofstream(archive / "contracts-2025-12-28.jsonl", std::ios::binary) << "x\n";		//今日 (01-05) - 7 日より前: 消す
	std::ofstream(archive / "contracts-2025-12-29.jsonl", std::ios::binary) << "x\n";		//境目: 残す
	std::ofstream(archive / ".contracts-2025-12-01.1.2.part", std::ios::binary) << "x\n";	//取り残しの退避途中: 消す
	std::ofstream(archive / "notes.txt", std::ios::binary) << "x\n";
	{
		testing::ScopedEnv logs("VESTIGIUM_LOGS_DIR", utf8(dir));
		testing::ScopedEnv retention("AUGUR_CONTRACT_LOG_RETENTION_DAYS", "7");
		const ClockOverride clock(kNewYear2026 + 4 * kDay + 3 * kHour);	//2026-01-05 12:00 JST
		auto identity = augur::contract([](int value) { return value; }, augur::ContractSpec{ "C-T4", "t4", "tests/augur_runtime_test.cpp" });
		CHECK_EQ(identity(1), 1);
	}
	const auto active = read_lines(dir / "contracts.jsonl");
	CHECK_EQ(active.size(), 1u);
	if (active.size() == 1) CHECK(active[0].find("\"contract\":\"C-T4\"") != std::string::npos);
	CHECK(read_lines(archive / "contracts-2026-01-02.jsonl") == std::vector<std::string>{ "old" });
	CHECK(!fs::exists(archive / "contracts-2025-12-28.jsonl"));
	CHECK(fs::exists(archive / "contracts-2025-12-29.jsonl"));
	CHECK(!fs::exists(archive / ".contracts-2025-12-01.1.2.part"));
	CHECK(fs::exists(archive / "notes.txt"));
	fs::remove_all(dir);
}

TEST(augur_runtime_portus_contract, "Augur: Portus 内部の契約 (C-1 page_fetch_count) も公開した実行時で同じ contracts.jsonl に書く") {
	const fs::path dir = temp_dir();
	{
		testing::ScopedEnv logs("VESTIGIUM_LOGS_DIR", utf8(dir));
		const ClockOverride clock(kObservedAt);
		CHECK_EQ(portus::page_fetch_count(10, 100), 11u);
	}
	const auto lines = read_lines(dir / "contracts.jsonl");
	CHECK_EQ(lines.size(), 1u);
	if (lines.size() == 1) {
		CHECK(lines[0].find("\"msg\":\"contract observed\"") != std::string::npos);
		CHECK(lines[0].find("\"contract\":\"C-1\"") != std::string::npos);
		CHECK(lines[0].find("\"observed_at\":\"2026-01-02T03:04:05.678Z\"") != std::string::npos);
	}
	fs::remove_all(dir);
}
