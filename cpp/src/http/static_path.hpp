// Domain: http-server
#pragma once
//静的配信で返すファイルの相対パスの規則 (src 内部専用)
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace portus::detail {

//'/' 区切りの区切りごとに分ける。区切りは空でなく [A-Za-z0-9._-] だけで、'.' で始まらず '.' で終わらないこと。
//  これで "..", ".", 絶対パス, '\', NUL, ':' (ドライブ・代替データストリーム), 二重の '/', Windows が末尾の '.' を落とす名前を拒否する。
//  規則に合わなければ nullopt
std::optional<std::vector<std::string>> split_static_path(std::string_view path);

}
