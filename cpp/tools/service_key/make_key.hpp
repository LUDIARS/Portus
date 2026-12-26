// Domain: service-access
#pragma once
//サービス間の接続に使う鍵を 1 つ作って置く
#include <filesystem>
#include <string>

#include "private_file.hpp"

namespace service_key {

struct MadeKey {
	Problem problem;			//空なら置けた
	std::string public_key;		//PEM。Cernere に登録する
	std::string fingerprint;	//公開鍵の SHA-256。登録で返る指紋と見比べる
};

//秘密鍵は path に置き、どこにも返さない
[[nodiscard]] MadeKey make_key(const std::filesystem::path& path);

}
