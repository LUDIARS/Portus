// Domain: web-source
#pragma once
//フィードなどの、少し崩れた XML を読む。Node 版の fast-xml-parser 4.5 と同じ木になる
//  (removeNSPrefix・trimValues・processEntities: false の設定。RSS・更新の監視・書誌が使っている)
//  閉じ忘れや名前の合わない閉じタグは失敗にしない。実体参照 (&amp; など) は、DOCTYPE で決めたものも含めて展開せず、そのまま残す
#include <string_view>

#include "portus/web/xml/node.hpp"

namespace portus::web::xml {

//CDATA の扱い。apart は、外の文と分けて持つ (Node::text)。as_text は、書かれたまま (空白も残して) 外の文に続ける (cdataPropName の無い設定。書誌だけ)
enum class Cdata { apart, as_text };

//text は妥当な UTF-8。戻り値は、いちばん外側の要素を子に持つ名前の無い要素。
//読めない形と、入れ子が 100 段を超えるものは std::runtime_error (文は Node 版と同じ)。大きさは呼ぶ側が抑える
[[nodiscard]] Node parse_loose(std::string_view text, Cdata cdata = Cdata::apart);

}
