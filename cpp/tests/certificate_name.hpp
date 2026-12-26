// Domain: foundation-runtime
#pragma once
//テスト専用。証明書に持ち主の名前 (CN) を付ける
#include <memory>

#include <openssl/x509.h>

namespace testing {

struct FreeName {
	void operator()(X509_NAME* name) const noexcept { X509_NAME_free(name); }
};

//証明書の中の名前は OpenSSL 4 では書き換えられない。自分の名前を作って写す
inline void set_subject(X509* certificate, const char* common_name) {
	const std::unique_ptr<X509_NAME, FreeName> name(X509_NAME_new());
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
	X509_NAME_add_entry_by_txt(name.get(), "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(common_name), -1, -1, 0);
	X509_set_subject_name(certificate, name.get());
}

}
