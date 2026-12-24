// Domain: observability
//公開ヘッダ augur/contract_runtime.hpp が C++17 の利用者から読めることの確認 (コンパイルだけ)。
//  この TU はどの実行ファイルにもリンクしない (CMakeLists の portus_augur_cxx17_check)。
//  ヘッダの mtime_ms・utf8_path は機能検査マクロで本体が変わるので、C++17 の TU を C++23 の libportus と
//  同じ実行ファイルに入れると inline 関数の定義が 2 つになる (ODR 違反)。実行するテストは augur_runtime_test.cpp (C++23) に置く
#include "augur/contract_runtime.hpp"

#include <string>

namespace portus_augur_cxx17_check {

//テンプレートの本体まで C++17 で実体化させる。呼ばれない
int instantiate() {
	auto doubled = augur::contract(
		[](int value) { return value * 2; },
		augur::ContractSpec{ "C-0", "00000000", "cpp/tests/augur_cxx17_check.cpp" },
		[](int value) { return value >= 0 ? augur::pass() : augur::fail("negative input"); },
		[](int result, int) -> bool { return result >= 0; });
	const auto checks = augur::predicates([](const std::string& text) { return !text.empty(); }, [](std::size_t length, const std::string&) { return length > 0; });
	std::string text = "x";
	const std::size_t length = augur::invoke_observed(augur::ContractSpec{ "C-0", "00000001", "cpp/tests/augur_cxx17_check.cpp" }, checks,
		[&]() { return text.size(); }, text);
	return doubled(1) + static_cast<int>(length) + static_cast<int>(augur::detail::mtime_ms(".") != 0) + static_cast<int>(augur::detail::utf8_path(text).empty());
}

}
