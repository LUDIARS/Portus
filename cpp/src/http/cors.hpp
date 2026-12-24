// Domain: http-server
#pragma once
//CORS の見出しの組み立て (src 内部専用)。応答への付与と preflight の 204 だけを持ち、いつ使うかはサーバーが決める
#include "portus/http.hpp"

namespace portus::detail {

//見出しとして送れない値・空のメソッドがあれば std::invalid_argument (サーバーの生成時に弾く)
void validate_cors_options(const CorsOptions& options);

//Access-Control-Allow-Origin と、"*" 以外なら Vary: Origin を足す。応答に既にあれば足さない
void add_cors_headers(const CorsOptions& options, HeaderList& headers);

//OPTIONS の preflight への 204。要求の Access-Control-Request-Headers を整えて返し、Vary に足す
Reply cors_preflight(const CorsOptions& options, const Headers& request);

}
