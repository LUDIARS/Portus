// Domain: http-server
#pragma once
//静的配信のファイルを確かめて読む (src 内部専用)。起動時と要求ごとに同じ検査を通す
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace portus::detail {

enum class StaticFileProblem { none, missing, link, not_regular, too_large };

//root (正規化済み) から segments を 1 つずつたどり、途中のディレクトリと本体がシンボリックリンク・リパースポイントでないこと、
//  本体が通常ファイルで max_bytes 以下であることを確かめる。none のとき size に長さを入れる
StaticFileProblem inspect_static_file(const std::filesystem::path& root, const std::vector<std::string>& segments,
	std::size_t max_bytes, std::uintmax_t& size);

struct StaticFileContent {
	std::string bytes;
	std::int64_t modified_ms = 0;	//最終更新 (UNIX エポック ms)
};

//inspect_static_file を通ったときだけ、max_bytes までを読む。読んでいる間に伸びて上限を超えた・読めないときも nullopt
std::optional<StaticFileContent> read_static_file(const std::filesystem::path& root, const std::vector<std::string>& segments,
	std::size_t max_bytes);

//root を正規化する。無い・ディレクトリでなければ std::invalid_argument
std::filesystem::path canonical_static_root(const std::filesystem::path& root);

const char* describe_static_problem(StaticFileProblem problem);

}
