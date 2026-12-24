// Domain: observability
#pragma once
//Vestigium のログの置き場所 (<logs_dir>/<service_code>) を決める
#include <filesystem>
#include <string_view>

namespace portus::detail {

//explicit_dir (UTF-8) が空白だけでなければそれ、次に環境変数 VESTIGIUM_LOGS_DIR、どちらも空白だけなら <cwd>/logs。
//  空白だけかの判定だけを ECMAScript の trim と同じ空白の集合で行い、パスには元の値を使う (Node の resolveLogsDir と同じ)。絶対パスにして正規化する。
//  環境変数は Windows ではワイド文字で読む (ANSI コードページを通さない)。explicit_dir が UTF-8 として読めなければ std::invalid_argument
std::filesystem::path resolve_vestigium_logs_dir(std::string_view explicit_dir);

}
