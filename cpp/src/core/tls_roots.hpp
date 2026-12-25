// Domain: foundation-runtime
#pragma once
//手元に根の無い相手を、OS に聞いて確かめる (src 内部専用)
#include <memory>

#include <openssl/ssl.h>
#include <openssl/x509.h>

namespace portus::detail {

struct X509Deleter {
	void operator()(X509* certificate) const { X509_free(certificate); }
};
using X509Ptr = std::unique_ptr<X509, X509Deleter>;

//サーバの証明書 leaf (相手が一緒に送った sent つき) がたどり着く、OS が信頼する根。無ければ null
//  ハンドシェイクの途中 (C の呼び戻し) から呼ぶので、例外を投げない
using RootFinder = X509Ptr (*)(X509* leaf, const STACK_OF(X509)* sent) noexcept;

//OS が手元の認証局のほかに、要るときに取り寄せる根を持つときの聞き先。持たない OS では null
extern const RootFinder kOsRootFinder;

//手元の認証局で根まで届かないときだけ finder に聞く。見つかった根はその接続だけで使い、context には足さない
//  finder は context より長く生きるものを指す
void ask_for_missing_roots(SSL_CTX* context, const RootFinder* finder);

}
