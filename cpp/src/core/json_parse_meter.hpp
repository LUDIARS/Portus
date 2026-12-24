// Domain: foundation-runtime
#pragma once
//Json::parse の上限 (JsonParseLimits) を解析 1 回の間だけ数える
#include <cstddef>
#include <optional>

#include "portus/json.hpp"

namespace portus::detail {

//予算に計上する大きさ (spec/feature/json-stringify.md の「予算への計上」。テストは仕様の値と突き合わせる)
//  文字列の中身 1 個に足す確保の丸め。reserve(n) は終端と 16 バイト単位の切り上げで高々 n + 16 バイトを取る (MSVC・libstdc++・libc++)
inline constexpr std::size_t kJsonTextSlackBytes = 16;
//  キーの索引 (std::set) の節 1 個。ポインタ 3 本と色 (ポインタ 1 本分に丸める) と、キーのハッシュと位置
inline constexpr std::size_t kJsonIndexNodeBytes = 4 * sizeof(void*) + 2 * sizeof(std::size_t);

//上限に掛かった理由の文言 (JsonLimitError の what に入れる)
const char* json_limit_text(JsonLimit limit) noexcept;

//各 admit_* は作る・確保する・降りる前に呼ぶ。上限に掛かったらその理由を返し (何も計上しない)、掛からなければ nullopt
class JsonParseMeter {
public:
	explicit JsonParseMeter(const JsonParseLimits& limits) noexcept;

	//値を読み始める前。depth は根を 0 とする絶対値
	std::optional<JsonLimit> admit_depth(std::size_t depth) const noexcept;
	//値を 1 つ作る前 (要素 1 個)。値の置き場は入れ物の admit_slots で数える
	std::optional<JsonLimit> admit_value() noexcept;
	//文字列 (値・キー) の中身を確保する前。source_bytes は引用符の間の元の長さで、復号後の長さの上限
	std::optional<JsonLimit> admit_text(std::size_t source_bytes) noexcept;
	//配列・オブジェクトの要素の置き場を capacity 個分に確保し直す前。slot_bytes は 1 個の大きさ
	std::optional<JsonLimit> admit_slots(std::size_t capacity, std::size_t slot_bytes) noexcept;
	//オブジェクトのキーの索引を作る前。MSVC の std::set は空でも番兵の節を 1 個確保する
	std::optional<JsonLimit> admit_index() noexcept;
	//オブジェクトのキーの索引に節を 1 個足す前
	std::optional<JsonLimit> admit_key() noexcept;

	//文字列の長さを先に測るか。予算を渡したときだけ測り、渡さなければ文字列を 1 回で読む
	bool measures_text() const noexcept { return budget_ != nullptr; }

private:
	std::optional<JsonLimit> charge(std::size_t bytes, std::size_t elements, std::size_t allocations) noexcept;

	std::size_t max_depth_;
	std::size_t max_values_;
	std::size_t values_ = 0;
	lorica::input_budget* budget_;
};

}
