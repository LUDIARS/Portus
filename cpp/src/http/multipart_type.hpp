// Domain: http-server
#pragma once
//multipart/form-data の Content-Type から boundary を取り出す (src 内部専用)
#include <string>
#include <string_view>

#include "portus/http_multipart.hpp"

namespace portus::detail {

//WHATWG の MIME 型の解析で essence が multipart/form-data なら、boundary 引数 (最初に現れた有効なもの) を boundary へ入れて ok。
//  型が違う・解析できない → not_multipart。boundary が無い・空・70 バイト超・RFC 2046 の bchars 以外・末尾が空白 → invalid_boundary
MultipartStatus multipart_boundary(std::string_view content_type, std::string& boundary);

}
