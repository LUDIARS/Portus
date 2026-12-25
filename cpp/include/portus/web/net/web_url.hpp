// Domain: web-source
#pragma once
//ブラウザと同じ決まりの URL (new URL)。url.hpp の URL に、日本語などのホスト名の扱いを足したもの
#include <optional>
#include <string>
#include <string_view>

#include "portus/web/net/url.hpp"

namespace portus::web::net {

using WebUrl = url::Url;

//new URL(text)。解釈できなければ nullopt
[[nodiscard]] std::optional<WebUrl> parse_web_url(std::string_view text);
//new URL(reference, base)
[[nodiscard]] std::optional<WebUrl> resolve_web_url(std::string_view reference, const WebUrl& base);

//new URL(text).hostname。解釈できなければ空
[[nodiscard]] std::string host_name_of(std::string_view text);

//正規表現の /^https?:\/\// に当たるか。URL として読めるかは見ない
[[nodiscard]] bool has_web_scheme(std::string_view text);
[[nodiscard]] bool is_http(const WebUrl& url);

}
