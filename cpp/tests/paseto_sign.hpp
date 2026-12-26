// Domain: foundation-runtime
#pragma once
//テスト専用の PASETO v4.public の署名。ライブラリは検証だけを持つ
#include <string>

namespace testing {

//seed は生の 32 バイト
std::string ed25519_sign(const std::string& seed, const std::string& message);
std::string sign_v4_public(const std::string& seed, const std::string& message, const std::string& footer = "",
	const std::string& implicit_assertion = "");

}
