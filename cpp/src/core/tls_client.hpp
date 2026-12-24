// Domain: foundation-runtime
#pragma once
//TLS のクライアント側の設定 (src 内部専用)。fetch の Channel と WebSocket の TcpConn が同じものを使う
#include <memory>
#include <string>

struct ssl_ctx_st;
struct ssl_st;

namespace portus {

//証明書を必ず検証する、TLS 1.2 以上のコンテキスト。ca_file が空なら OS の CA を使い、読み込みが重いので使い回す
//  CA を読めなければ std::runtime_error
std::shared_ptr<ssl_ctx_st> tls_client_context(const std::string& ca_file);

//接続先の名前を設定する。名前なら SNI を送って証明書の名前と、IP アドレスなら証明書の IP アドレスと照合する。失敗は false
bool tls_expect_host(ssl_st* ssl, const std::string& host);

//ハンドシェイクが失敗した理由。証明書の検証で落ちたときはその理由。OpenSSL のエラーは消費する
std::string tls_handshake_error(ssl_st* ssl);

//what に、溜まっている OpenSSL のエラーの先頭を足した文。エラーは消費する
std::string tls_error_text(const char* what);

}
