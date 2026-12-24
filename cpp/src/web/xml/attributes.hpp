// Domain: web-source
#pragma once
//開始タグの中の属性 (xml/loose_parser.cpp だけが使う)
#include <string>
#include <string_view>

#include "portus/web/xml/node.hpp"

namespace portus::web::xml {

//name="value" と name='value' の並びを node に書く。引用符の無いものは読み飛ばす。名前空間 (とその宣言の xmlns) は除く
void read_attributes(std::string_view text, Node& node);

}
