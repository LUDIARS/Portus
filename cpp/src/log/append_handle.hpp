// Domain: observability
#pragma once
//OS の追記専用ハンドル。append_handle.cpp が Windows (CreateFileW + FILE_APPEND_DATA) と POSIX (open + O_APPEND) で実装する
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <system_error>

namespace portus::detail {

using AppendHandle = std::intptr_t;	//Windows は HANDLE (_get_osfhandle と同じ持ち方)、POSIX は fd
constexpr AppendHandle kNoAppendHandle = -1;

//path を追記専用で開く (無ければ作る)。書き込みは位置を見ずに常にファイルの末尾へ行き、
//  同じファイルを開いた他の書き手 (別プロセス・別のハンドル) と書く位置を取り合わない。
//  子プロセスへ継承しない。Windows では他のプロセスの読み書き・削除・改名を妨げない。パスに NUL があれば invalid_argument
[[nodiscard]] std::error_code open_append_handle(const std::filesystem::path& path, AppendHandle& out);

//bytes を 1 回の呼び出しで OS へ渡す。OS が一部しか受け取らなかったときだけ、残りを続けて渡す。バッファしない
[[nodiscard]] std::error_code write_append_handle(AppendHandle handle, std::string_view bytes);

void close_append_handle(AppendHandle handle);	//kNoAppendHandle なら何もしない

}
