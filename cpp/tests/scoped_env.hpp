// Domain: observability
#pragma once
//テストの間だけ環境変数を差し替え、抜けるときに元へ戻す。値は UTF-8 (Windows ではワイド文字で設定する)。
//  本体は scoped_env.cpp に置く (C++17 と C++23 の両方のテスト TU から読むので、inline の本体を標準の版で変えない)
#include <optional>
#include <string>

namespace testing {

class ScopedEnv {
public:
	ScopedEnv(const char* name, const std::string& utf8_value);
	~ScopedEnv();

	ScopedEnv(const ScopedEnv&) = delete;
	ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
	std::string name_;
#ifdef _WIN32
	std::wstring wide_name_;
	std::optional<std::wstring> previous_;
#else
	std::optional<std::string> previous_;
#endif
};

}
