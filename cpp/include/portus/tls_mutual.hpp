// Domain: foundation-runtime
#pragma once
//両端が証明書を示し合う TLS 1.3 (サービス間の接続)。検証を無効にする設定は持たない
//  TLS 1.2 以下・ALPN の不一致・証明書を示さない相手・有効期間の外の証明書・verify_peer が断った相手は、ハンドシェイクで失敗する
//  セッションの再開と early data は使わない (接続のたびに相手を確かめる。early data は再送できる)
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct ssl_ctx_st;

namespace portus {

//相手が示した葉の証明書。verify_peer の中でだけ有効
struct TlsPeerView {
	std::string_view key_sha256;		//公開鍵 (SubjectPublicKeyInfo の DER) の SHA-256。小文字 hex
	std::string_view certificate_der;	//証明書の DER。発行者の署名は確かめていない
};

//相手の名前 (サービスコードなど) を返す。受け入れないなら空。例外も拒否として扱う
//  ハンドシェイクの途中にループスレッドで呼ぶので、待たずに答える。相手が秘密鍵を持つことは、この後に TLS が確かめる
using TlsPeerVerifier = std::function<std::optional<std::string>(const TlsPeerView& peer)>;

enum class TlsRole { client, server };

struct TlsMutualConfig {
	std::string certificate_chain_pem;	//葉の証明書を先頭に
	std::string private_key_pem;		//秘匿値。ログに出さない
	std::string alpn;					//両端で一致しなければつながない。1 〜 255 バイト
	TlsPeerVerifier verify_peer;		//必須
};

//TcpConn::enable_tls_mutual に渡す設定。複数の接続で使い回す
class TlsMutualContext {
public:
	struct Created {
		std::shared_ptr<const TlsMutualContext> context;	//使えない設定なら空
		std::string problem;								//空のときの理由。鍵の中身は入れない
	};
	[[nodiscard]] static Created create(TlsRole role, TlsMutualConfig config);

	~TlsMutualContext();
	TlsMutualContext(const TlsMutualContext&) = delete;
	TlsMutualContext& operator=(const TlsMutualContext&) = delete;

	TlsRole role() const { return role_; }
	ssl_ctx_st* native_handle() const { return ctx_; }

private:
	struct Callbacks;	//OpenSSL から呼ばれる関数

	TlsMutualContext(TlsRole role, std::string alpn, TlsPeerVerifier verify_peer);
	void configure();

	TlsRole role_;
	std::string alpn_;	//長さ 1 バイトと名前 (TLS の並びの形)
	TlsPeerVerifier verify_peer_;
	ssl_ctx_st* ctx_ = nullptr;
};

//証明書 (PEM) の公開鍵の指紋。TlsPeerView::key_sha256 と同じ値で、相手の登録に使う。読めなければ空
[[nodiscard]] std::optional<std::string> tls_key_sha256(std::string_view certificate_pem);
//公開鍵だけの PEM (BEGIN PUBLIC KEY) の指紋。上と同じ値。秘密鍵の PEM は受けない。読めなければ空
[[nodiscard]] std::optional<std::string> tls_public_key_sha256(std::string_view public_key_pem);

//秘密鍵から、自分の証明書を作る (PEM)。鍵が読めない・Ed25519 でないなら std::invalid_argument
//  相手は指紋だけで確かめるので、証明書は配らず、起動のたびに作ればよい。期限は 10 年で、鍵の期限は登録の側が持つ
[[nodiscard]] std::string tls_self_signed(std::string_view private_key_pem);

}
