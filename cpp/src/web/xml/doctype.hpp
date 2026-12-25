// Domain: web-source
#pragma once
//DOCTYPE の宣言 (xml/loose_parser.cpp だけが使う)
#include <cstddef>
#include <string_view>

namespace portus::web::xml {

//at は "<!DOCTYPE" の "<"。終わりの ">" の位置を返す。中の宣言は使わないが、外を参照する実体や崩れた宣言は、Node 版と同じ文の std::runtime_error にする
[[nodiscard]] std::size_t skip_doctype(std::string_view text, std::size_t at);

}
