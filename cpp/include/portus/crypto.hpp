// Domain: foundation-runtime
#pragma once
//暗号まわりの入口。プリミティブは OpenSSL (libcrypto) を呼ぶだけで、自作しない
//バイト列は std::string で持つ
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace portus {

std::string random_bytes(std::size_t n);
std::string sha1(std::string_view data);
std::string sha256(std::string_view data);
std::string hmac_sha256(std::string_view key, std::string_view data);
std::string hkdf_sha256(std::string_view salt, std::string_view ikm, std::string_view info, std::size_t length);

//AES-128-GCM。戻り値は 暗号文 + 16 バイトのタグ
std::string aes128gcm_encrypt(std::string_view key, std::string_view nonce, std::string_view plaintext);

//P-256。秘密鍵は 32 バイト、公開鍵は 65 バイトの非圧縮形式 (0x04 || X || Y)
struct P256KeyPair {
	std::string private_key;
	std::string public_key;
};
P256KeyPair p256_generate();
std::string p256_public_from_private(std::string_view private_key);
std::string p256_ecdh(const P256KeyPair& own, std::string_view peer_public);
std::string p256_sign_sha256(const P256KeyPair& key, std::string_view message);	//64 バイト (r || s)
bool p256_verify_sha256(std::string_view public_key, std::string_view message, std::string_view signature);

//Ed25519 (RFC 8032 の pure Ed25519) の検証。公開鍵は生の 32 バイト、署名は 64 バイト。長さ違い・不一致は false
bool ed25519_verify(std::string_view public_key, std::string_view message, std::string_view signature);

//PEM の Ed25519 公開鍵を生の 32 バイトで返す。Node の createPublicKey({ format: 'pem' }) と同じ順で読む:
//  "PUBLIC KEY" (SPKI) → "RSA PUBLIC KEY" (PKCS#1) → "CERTIFICATE" (X.509 の公開鍵) → パスフレーズ無しの秘密鍵 ("PRIVATE KEY" など) から導出
//  先に見つかった形で確定し、後ろの形は試さない。読めない・Ed25519 以外・暗号化された秘密鍵・kPemMaxBytes 超は nullopt
constexpr std::size_t kPemMaxBytes = 64 * 1024;
std::optional<std::string> ed25519_public_from_pem(std::string_view pem);

//新しい Ed25519 の鍵。private_key は PKCS#8 (BEGIN PRIVATE KEY)、public_key は SPKI (BEGIN PUBLIC KEY)
struct Ed25519PemPair {
	std::string private_key;	//秘匿値。ログに出さない
	std::string public_key;
};
Ed25519PemPair ed25519_generate_pem();

//定数時間の比較 (CRYPTO_memcmp)。長さが違えば false (長さは隠さない)
bool constant_time_equal(std::string_view a, std::string_view b);

std::string hex(std::string_view data);
std::string base64_encode(std::string_view data);
std::string base64url_encode(std::string_view data);			//パディング無し
bool base64_decode(std::string_view text, std::string& out);	//標準 / URL 安全のどちらも受ける。不正なら false

//Node の Buffer.from(text, 'base64') と同じ寛容な復号。失敗しない
//  標準 / URL 安全のどちらの文字も 6 ビット値として採り、それ以外の文字 (空白・改行など) は読み飛ばし、'=' で打ち切る
//  有効文字 4 個ごとに 3 バイト。端数が 2 個なら 1 バイト、3 個なら 2 バイト、1 個なら捨てる。余りビットは見ない
std::string base64_decode_lenient(std::string_view text);

//正規形だけを受ける復号。不正なら false で、out は空にする
bool base64url_decode_strict(std::string_view text, std::string& out);	//[A-Za-z0-9_-] だけ。'=' 不可、余りビットは 0
bool hex_decode(std::string_view text, std::string& out);				//偶数長の [0-9a-fA-F] だけ

}
