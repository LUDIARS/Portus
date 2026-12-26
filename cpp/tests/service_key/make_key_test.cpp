// Domain: service-access
#include "make_key.hpp"

#include "portus/crypto.hpp"
#include "portus/id.hpp"
#include "portus/tls_mutual.hpp"
#include "reading_rights.hpp"
#include "test.hpp"

#include <fstream>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;
using service_key::make_key;

namespace {

struct Folder {
	Folder() : path(fs::temp_directory_path() / fs::path(u8"portus-鍵-" + unique())) { fs::create_directory(path); }
	~Folder() {
		std::error_code ignored;
		fs::remove_all(path, ignored);
	}
	Folder(const Folder&) = delete;
	Folder& operator=(const Folder&) = delete;

	const fs::path path;

private:
	static std::u8string unique() {
		const std::string id = portus::uuidv4();
		return std::u8string(id.begin(), id.end());
	}
};

std::string read(const fs::path& path) {
	std::ifstream in(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), {});
}

}

TEST(service_key_works, "鍵: 置いた秘密鍵から作った証明書の指紋が、画面に出す公開鍵の指紋と同じ") {
	const Folder folder;
	const auto made = make_key(folder.path / "service.pem");
	CHECK_EQ(made.problem, "");
	const std::string secret = read(folder.path / "service.pem");
	CHECK(secret.starts_with("-----BEGIN PRIVATE KEY-----\n"));
	CHECK(made.public_key.starts_with("-----BEGIN PUBLIC KEY-----\n"));
	CHECK_EQ(made.fingerprint.size(), std::size_t{ 64 });
	CHECK(portus::tls_key_sha256(portus::tls_self_signed(secret)) == made.fingerprint);
	CHECK(portus::ed25519_public_from_pem(secret) == portus::ed25519_public_from_pem(made.public_key));
	CHECK(made.fingerprint != make_key(folder.path / "other.pem").fingerprint);
}

TEST(service_key_is_private, "鍵: 誰でも読めるフォルダに置いても、読めるのは作った利用者だけ") {
	const Folder folder;
	testing::share_folder_with_everyone(folder.path);
	{ std::ofstream(folder.path / "usual.txt") << "x"; }
	CHECK(!testing::only_me(folder.path / "usual.txt"));	//確かめ方が、開いた物を見分けること
	CHECK_EQ(make_key(folder.path / "service.pem").problem, "");
	CHECK(testing::only_me(folder.path / "service.pem"));
	CHECK(!read(folder.path / "service.pem").empty());
}

TEST(service_key_never_overwrites, "鍵: もう何かある所には置かず、中身も変えない") {
	const Folder folder;
	const auto first = make_key(folder.path / "service.pem");
	const std::string kept = read(folder.path / "service.pem");
	const auto second = make_key(folder.path / "service.pem");
	CHECK(!second.problem.empty());
	CHECK(second.public_key.empty() && second.fingerprint.empty());
	CHECK_EQ(read(folder.path / "service.pem"), kept);
	CHECK(!make_key(folder.path).problem.empty());

	//行き先の無いリンクも「何かある」。たどって作らない
	std::error_code refused;	//Windows では、リンクを作る権限が無いことがある
	fs::create_symlink(folder.path / "target.pem", folder.path / "link.pem", refused);
	if (!refused) {
		CHECK(!make_key(folder.path / "link.pem").problem.empty());
		CHECK(!fs::exists(folder.path / "target.pem"));
	}
}

TEST(service_key_needs_the_folder, "鍵: フォルダが無ければ断り、作らない") {
	const Folder folder;
	CHECK(!make_key(folder.path / "missing" / "service.pem").problem.empty());
	CHECK(!fs::exists(folder.path / "missing"));
}
