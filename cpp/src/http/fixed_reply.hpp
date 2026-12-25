// Domain: http-server
#pragma once
//ハンドラを通さずにサーバーが返す応答 (src 内部専用)。既定の本文と、差し替え口の呼び出しだけを持つ
#include <string_view>

#include "portus/http.hpp"

namespace portus::detail {

Reply default_not_found();		//404 "not found."
Reply default_body_too_large();	//413 "payload too large."
Reply default_internal_error();	//500 "internal error."
Reply default_server_busy();	//503 "server busy."

//差し替え口があれば呼ぶ。無い・例外を投げた・送れない見出しを入れたときは fallback を返す
//  (例外と見出しの不正は hook の名前と一緒にエラーログへ残す)
Reply build_fixed_reply(const HeadReplyBuilder& build, const RequestHead& head, Reply fallback, const Logger& log, std::string_view hook);

}
