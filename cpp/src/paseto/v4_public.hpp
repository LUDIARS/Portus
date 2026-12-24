// Domain: foundation-runtime
#pragma once
//v4.public の内部部品。トークンの分解と署名の照合を 1 回の分解で複数の鍵に使えるよう分けておく
#include "portus/paseto.hpp"

namespace portus::detail {

struct PasetoToken {
	std::string message;		//m
	std::string footer;			//f
	std::string signature;		//64 バイト
	std::string signed_bytes;	//PAE("v4.public.", m, f, i)
};

//"v4.public." の確認、本体とフッタの正規形 base64url 復号、PAE の組み立てまで。署名はまだ見ない
std::optional<PasetoToken> parse_v4_public_token(std::string_view token, std::string_view implicit_assertion, std::size_t max_token_bytes);

bool verify_v4_public_signature(const PasetoToken& token, std::string_view public_key);

//署名済みの m を JSON として読み、claim 層を通す
std::optional<PasetoVerified> accept_v4_public_payload(const PasetoToken& token, const PasetoVerifyOptions& options);

}
