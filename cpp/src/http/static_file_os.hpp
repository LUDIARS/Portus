// Domain: http-server
#pragma once
//静的配信のファイル検査のうち、OS で読み方が変わるもの (src 内部専用)。実装は static_file_os_win.cpp / static_file_os_posix.cpp
#include <cstdint>
#include <filesystem>

namespace portus::detail {

//配ってはいけないリンクか。Windows はシンボリックリンクに限らず、ジャンクションなどのリパースポイントを全部含む
[[nodiscard]] bool is_static_link(const std::filesystem::path& path, const std::filesystem::file_status& status);

//最終更新を UNIX エポック ms で読む。Node (libuv) と同じく、Windows は FILETIME を、POSIX は stat の時刻をそのまま換算する
[[nodiscard]] bool static_modified_epoch_ms(const std::filesystem::path& path, std::int64_t& out);

}
