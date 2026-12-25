// Domain: foundation-runtime
#pragma once
//テスト専用の証明書。毎回作る使い捨て
#include <string>

namespace testing {

struct Pem {
	std::string certificate;
	std::string private_key;
};

//自己署名 (P-256)。有効期間は今からの秒で指定する
Pem make_self_signed(const char* host = "localhost", long not_before = -60, long not_after = 3600);

//認証局 (自己署名の根) と、それが署名したサーバの証明書
Pem make_authority(const char* name);
Pem make_issued(const Pem& authority, const char* host = "localhost", long not_before = -60, long not_after = 3600);

}
