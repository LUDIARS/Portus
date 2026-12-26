// Domain: service-access
#include "reading_rights.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace testing {

namespace {

constexpr uid_t kNobody = 65534;

//管理者で動いているときだけ、本当に別の利用者になって開いてみる
bool someone_else_reads(const std::filesystem::path& file) {
	if (::geteuid() != 0) return false;
	const pid_t child = ::fork();
	if (child == 0) {
		if (::setgid(kNobody) != 0 || ::setuid(kNobody) != 0) ::_exit(1);
		::_exit(::open(file.c_str(), O_RDONLY | O_CLOEXEC) < 0 ? 0 : 1);
	}
	int status = -1;
	return child < 0 || ::waitpid(child, &status, 0) != child || status != 0;
}

}

void share_folder_with_everyone(const std::filesystem::path& folder) {
	std::filesystem::permissions(folder, std::filesystem::perms::all);
	::umask(0);
}

bool only_me(const std::filesystem::path& file) {
	struct stat seen {};
	if (::stat(file.c_str(), &seen) != 0) return false;
	return (seen.st_mode & 07777) == 0600 && seen.st_uid == ::geteuid() && !someone_else_reads(file);
}

}
