// Domain: web-source
#pragma once
//日本語などの入ったホスト名を、DNS で引ける ASCII の名前にする (IDNA)
#include <optional>
#include <string>
#include <string_view>

namespace portus::web::net {

//"日本語.jp" → "xn--wgv71a119e.jp"。ASCII だけなら小文字にするだけ。名前に使えない文字があれば nullopt
//  文字のそろえは、全角の英数字と「。」、基本的な大文字だけ (Unicode の表を持たない)。
//  Node 版と違う名前になっても、引いた先のアドレスは必ず調べるので、守りは変わらない
[[nodiscard]] std::optional<std::string> ascii_host_name(std::string_view host);

}
