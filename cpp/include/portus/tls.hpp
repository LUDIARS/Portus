// Domain: foundation-runtime
#pragma once
//TLS の待ち受け (サーバ側)。HttpServerOptions::tls に渡すと、受けた接続を TLS で包む
//  証明書と秘密鍵は PEM の文字列で受け取る (ファイルに置かず、環境変数などから注入する運用のため)
#include <memory>
#include <string_view>

struct ssl_ctx_st;

namespace portus {

class TlsServerContext {
public:
	//certificate_chain_pem: 葉の証明書を先頭に、続けて中間 CA。private_key_pem: 葉の証明書の秘密鍵 (PKCS#8 / 従来形式)
	//  PEM が読めない・鍵が証明書と対でない・大きすぎるときは std::invalid_argument。TLS 1.2 以上だけを受ける
	static std::shared_ptr<const TlsServerContext> from_pem(std::string_view certificate_chain_pem, std::string_view private_key_pem);

	~TlsServerContext();
	TlsServerContext(const TlsServerContext&) = delete;
	TlsServerContext& operator=(const TlsServerContext&) = delete;

	ssl_ctx_st* native_handle() const { return ctx_; }

private:
	explicit TlsServerContext(ssl_ctx_st* ctx) : ctx_(ctx) {}
	ssl_ctx_st* ctx_;
};

}
