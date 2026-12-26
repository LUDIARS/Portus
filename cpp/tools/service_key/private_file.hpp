// Domain: service-access
#pragma once
//今の利用者だけが読める、新しいファイル
#include <filesystem>
#include <string>
#include <string_view>

namespace service_key {

//置けなかった理由 (画面に出す文)。空なら置けた
using Problem = std::string;

//path に新しいファイルを作り、contents を書く。読み書きできるのは、今の利用者だけ
//  path に何かあれば (リンクも)、触らずに断る。フォルダは作らない
//  許可は、中身を書く前に読み戻して確かめる。許可を持てない場所 (FAT など) と、途中で失敗したときは、何も残さない
[[nodiscard]] Problem place_private_file(const std::filesystem::path& path, std::string_view contents);

}
