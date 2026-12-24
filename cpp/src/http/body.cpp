// Domain: http-server
#include "portus/http.hpp"

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <string_view>
#include <vector>

#include "../core/json_object_builder.hpp"
#include "portus/util.hpp"

namespace portus {

namespace {

//src のキーは重複しない (Json::parse と parse_query_string が後勝ちでまとめている) ので、索引は dst の分だけでよく、
//  足したキーは載せない。索引は dst のメンバーの位置をキーの順に並べたもので、二分探索で引く
//  (衝突を狙ったキーを大量に送られても 2 乗時間にならない)。同じキーが dst に重複していれば最初のものを引く
void assign_safe(Json& dst, const Json& src, const Json& skip) {
	if (src.members().empty()) return;
	Json::Object out = dst.members();
	std::vector<std::size_t> order(out.size());
	std::iota(order.begin(), order.end(), std::size_t{ 0 });
	std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return out[a].first < out[b].first; });
	const auto before = [&](std::size_t i, std::string_view key) { return std::string_view(out[i].first) < key; };
	out.reserve(out.size() + src.members().size());
	for (const Json::Member& m : src.members()) {
		if (!is_safe_key(m.first) || skip.find(m.first)) continue;
		const auto at = std::lower_bound(order.begin(), order.end(), std::string_view(m.first), before);
		if (at != order.end() && out[*at].first == m.first) out[*at].second = m.second;
		else out.emplace_back(m.first, m.second);
	}
	dst = Json::from_members(std::move(out));
}

}

//Json::set は線形探索なので、キーが大量の入力を 1 つずつ set すると 2 乗時間になる。索引付きの組み立てを使う
//同じキーは後勝ちで、最初に現れた位置に置く (Json::set と同じ)
Json parse_query_string(std::string_view qs) {
	detail::JsonObjectBuilder out;
	if (!qs.empty() && qs[0] == '?') qs.remove_prefix(1);
	for (const std::string& pair : split(qs, '&')) {
		if (pair.empty()) continue;
		const std::size_t eq = pair.find('=');
		std::string key = percent_decode_form(std::string_view(pair).substr(0, eq));
		const std::string value = eq == std::string::npos ? "" : percent_decode_form(std::string_view(pair).substr(eq + 1));
		if (is_safe_key(key)) out.set(std::move(key), Json(value));
	}
	return out.take();
}

void merge_body(Json& dst, std::string_view text, const Json& skip) {
	if (text.empty()) return;
	try {
		//オブジェクト以外 (配列・数値など) は足すキーが無い。生のボディは ctx.body で読める
		assign_safe(dst, Json::parse(text), skip);
		return;
	} catch (const JsonError&) {
		//JSON でなければフォーム形式として読む
	}
	assign_safe(dst, parse_query_string(text), skip);
}

}
