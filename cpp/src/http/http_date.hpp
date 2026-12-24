// Domain: http-server
#pragma once
//HTTP の日時表記 (src 内部専用)。Cookie の Expires と静的配信の Last-Modified が使う
#include <cstdint>
#include <string>

namespace portus::detail {

//JS の Date.prototype.toUTCString と同じ形 ("Thu, 01 Jan 1970 00:00:00 GMT")。
//  秒未満は切り捨てる (負の時刻は過去側へ丸める)。年は 4 桁以上、紀元前は "-0001" のように符号を付ける
std::string http_date(std::int64_t epoch_ms);

}
