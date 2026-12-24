// Domain: http-server
#include "portus/http.hpp"

#include "portus/util.hpp"

namespace portus {

//ctx.query は同じキーを後勝ちでまとめ、ボディとパス変数も混ぜる。署名や画面遷移の判定のように
//最初に現れた値をクエリだけから読みたい呼び出し側のために、要求行のターゲットを先頭から走査する
std::optional<std::string> first_query_value(std::string_view target, std::string_view key) {
	const std::size_t q = target.find('?');
	if (q == std::string_view::npos) return std::nullopt;
	std::string_view rest = target.substr(q + 1);
	while (!rest.empty()) {
		const std::size_t amp = rest.find('&');
		const std::string_view pair = rest.substr(0, amp);
		rest = amp == std::string_view::npos ? std::string_view() : rest.substr(amp + 1);
		if (pair.empty()) continue;
		const std::size_t eq = pair.find('=');
		if (percent_decode_form(pair.substr(0, eq)) != key) continue;
		return eq == std::string_view::npos ? std::string() : percent_decode_form(pair.substr(eq + 1));
	}
	return std::nullopt;
}

}
