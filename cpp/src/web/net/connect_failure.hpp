// Domain: web-source
#pragma once
//つなげなかったわけの、OS ごとの番号と名前 (名前は Node の code と同じ)

namespace portus::web::net {

[[nodiscard]] int last_connect_error();
[[nodiscard]] const char* connect_failure_name(int code);

}
