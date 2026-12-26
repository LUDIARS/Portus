// Domain: service-access
//許可は所有者の読み書きだけ (0600)。Windows は private_file_win.cpp
#include "private_file.hpp"

#include <cerrno>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace service_key {

namespace {

constexpr mode_t kOwnerOnly = S_IRUSR | S_IWUSR;
constexpr mode_t kAllBits = 07777;

Problem failed(const char* what) {
	return std::string(what) + ": " + std::generic_category().message(errno);
}

//作ったファイル。仕上がらなければ消す
class NewFile {
public:
	explicit NewFile(const std::filesystem::path& path)
		: path_(path), fd_(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, kOwnerOnly)) {}
	~NewFile() {
		if (fd_ < 0) return;
		::close(fd_);
		if (!keep_) ::unlink(path_.c_str());
	}
	NewFile(const NewFile&) = delete;
	NewFile& operator=(const NewFile&) = delete;

	bool made() const { return fd_ >= 0; }
	void keep() { keep_ = true; }

	//umask で狭まっていても、フォルダの既定の許可で広がっていても、決めた形にそろえる
	bool owner_only() const {
		struct stat seen {};
		return ::fchmod(fd_, kOwnerOnly) == 0 && ::fstat(fd_, &seen) == 0 && S_ISREG(seen.st_mode)
			&& (seen.st_mode & kAllBits) == kOwnerOnly && seen.st_uid == ::geteuid();
	}

	bool write(std::string_view rest) const {
		while (!rest.empty()) {
			const ssize_t done = ::write(fd_, rest.data(), rest.size());
			if (done < 0 && errno == EINTR) continue;
			if (done <= 0) return false;
			rest.remove_prefix(static_cast<std::size_t>(done));
		}
		return ::fsync(fd_) == 0;
	}

private:
	std::filesystem::path path_;
	int fd_;
	bool keep_ = false;
};

}

Problem place_private_file(const std::filesystem::path& path, std::string_view contents) {
	NewFile file(path);
	if (!file.made()) return errno == EEXIST ? Problem("もうファイルがあります。上書きはしません") : failed("ファイルを作れません");
	if (!file.owner_only()) return "この場所では、ほかの利用者に読ませない許可を付けられません";
	if (!file.write(contents)) return failed("書き込めません");
	file.keep();
	return {};
}

}
