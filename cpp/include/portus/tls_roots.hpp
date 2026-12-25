// Domain: foundation-runtime
#pragma once
//OS が信頼する認証局。自分で SSL_CTX を持つ利用側も、fetch や wss と同じ認証局で相手を確かめられる

struct ssl_ctx_st;

namespace portus {

//OS の認証局を context に読ませる。確かめるかどうか (SSL_CTX_set_verify) は変えない。読めなければ false (OpenSSL のエラーは残る)
//  Windows は公開の認証局の一部しか手元に持たず、残りは要るときに取り寄せる。根が見つからない相手では Windows に聞き、
//  Windows が信頼すると答えた根だけを足して、名前・期限・署名を OpenSSL で確かめ直す。取り寄せる間、ハンドシェイクは待つ
[[nodiscard]] bool tls_trust_system_roots(ssl_ctx_st* context);

}
