// Domain: web-source
#pragma once
//ページやフィードのバイト列を UTF-8 にする (TextDecoder と同じ)
#include <optional>
#include <string>
#include <string_view>

namespace portus::web::charset {

//label は charset= に書かれる名前 (小文字)。知らない名前は nullopt。読めない列は U+FFFD にする
//  中国語・韓国語の文字コード (gbk・gb18030・big5・euc-kr) は持っていない
[[nodiscard]] std::optional<std::string> decode(std::string_view bytes, std::string_view label);

}
