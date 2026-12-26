// Domain: foundation-runtime
#include "paseto_sign.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>

#include <openssl/evp.h>

#include "portus/crypto.hpp"
#include "test.hpp"

namespace testing {

namespace {

struct PkeyFree {
	void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
};
struct MdCtxFree {
	void operator()(EVP_MD_CTX* p) const { EVP_MD_CTX_free(p); }
};

void append_le64(std::string& out, std::uint64_t n) {
	for (int i = 0; i < 8; ++i) {
		out.push_back(static_cast<char>(i == 7 ? (n & 0x7F) : (n & 0xFF)));
		n >>= 8;
	}
}

std::string pae(std::initializer_list<std::string> pieces) {
	std::string out;
	append_le64(out, pieces.size());
	for (const std::string& piece : pieces) {
		append_le64(out, piece.size());
		out += piece;
	}
	return out;
}

}

//テスト側の署名は OpenSSL を直接呼び、PAE も自前で組む (ライブラリの実装と独立に作る)
std::string ed25519_sign(const std::string& seed, const std::string& message) {
	std::unique_ptr<EVP_PKEY, PkeyFree> key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
		reinterpret_cast<const unsigned char*>(seed.data()), seed.size()));
	std::unique_ptr<EVP_MD_CTX, MdCtxFree> ctx(EVP_MD_CTX_new());
	std::string signature(64, '\0');
	std::size_t len = signature.size();
	if (!key || !ctx || EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) != 1
		// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
		|| EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(&signature[0]), &len,
			// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL の C API へ渡すバイト型への読み替え (§C2.5)
			reinterpret_cast<const unsigned char*>(message.data()), message.size()) != 1) {
		testing::report_failure(__FILE__, __LINE__, "Ed25519 signing failed");
	}
	return signature;
}

std::string sign_v4_public(const std::string& seed, const std::string& message, const std::string& footer,
	const std::string& implicit_assertion) {
	const std::string signature = ed25519_sign(seed, pae({ "v4.public.", message, footer, implicit_assertion }));
	std::string token = "v4.public." + portus::base64url_encode(message + signature);
	if (!footer.empty()) token += "." + portus::base64url_encode(footer);
	return token;
}

}
