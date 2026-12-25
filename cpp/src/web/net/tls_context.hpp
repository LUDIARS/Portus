// Domain: web-source
#pragma once
//TLS のクライアントの設定。証明書を必ず確かめる
#include <string>

struct ssl_ctx_st;
struct ssl_st;

namespace portus::web::net {

//TLS 1.2 以上で、OS の認証局だけを信じる。1 度だけ作って使い回す。認証局を読めなければ FetchError
[[nodiscard]] ssl_ctx_st* client_tls_context();

//相手に名前を伝え (SNI)、証明書がその名前 (IP アドレスならそのアドレス) のものかを確かめるようにする
[[nodiscard]] bool expect_certificate_for(ssl_st* ssl, const std::string& host);

}
