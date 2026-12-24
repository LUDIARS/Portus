// Domain: observability
#pragma once
//Vestigium 形式の出力先が使う、OS で書き方が変わる 2 つ (src 内部専用)。実装は vestigium_os_win.cpp / vestigium_os_posix.cpp
#include <string>
#include <system_error>

namespace portus::detail {

[[nodiscard]] long current_process_id();

//標準エラーに出す失敗の説明。Windows の system_category の文は ANSI コードページの各国語になるので、番号だけを出す
[[nodiscard]] std::string describe_os_error(const std::error_code& error);

}
