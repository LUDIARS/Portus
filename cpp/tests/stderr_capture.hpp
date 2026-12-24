// Domain: observability
#pragma once
//テストの間だけ標準エラー (fd 2) を一時ファイルへ向け、書かれたものを取り出す。
//  捕まえている間は CHECK を書かない (失敗の報告も標準エラーへ出るので、捕まえた中身に混ざる)
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "portus/id.hpp"

namespace testing {

class StderrCapture {
public:
	StderrCapture() : path_(std::filesystem::temp_directory_path() / ("portus-stderr-" + portus::uuidv4())) {
		std::fflush(stderr);
#ifdef _WIN32
		if (_wsopen_s(&file_, path_.c_str(), _O_CREAT | _O_TRUNC | _O_WRONLY | _O_BINARY, _SH_DENYNO, _S_IREAD | _S_IWRITE) != 0) file_ = -1;
		saved_ = file_ >= 0 ? _dup(2) : -1;
		active_ = saved_ >= 0 && _dup2(file_, 2) == 0;
#else
		file_ = ::open(path_.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
		saved_ = file_ >= 0 ? ::dup(2) : -1;
		active_ = saved_ >= 0 && ::dup2(file_, 2) >= 0;
#endif
	}

	~StderrCapture() {
		(void)stop();
		std::error_code ignored;
		std::filesystem::remove(path_, ignored);
	}

	StderrCapture(const StderrCapture&) = delete;
	StderrCapture& operator=(const StderrCapture&) = delete;

	bool active() const { return active_; }

	//標準エラーを元に戻し、捕まえた中身を返す。2 回目以降は空
	std::string stop() {
		if (stopped_) return std::string();
		stopped_ = true;
		std::fflush(stderr);
#ifdef _WIN32
		if (active_) _dup2(saved_, 2);
		if (saved_ >= 0) _close(saved_);
		if (file_ >= 0) _close(file_);
#else
		if (active_) ::dup2(saved_, 2);
		if (saved_ >= 0) ::close(saved_);
		if (file_ >= 0) ::close(file_);
#endif
		std::ifstream in(path_, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

private:
	std::filesystem::path path_;
	int file_ = -1;
	int saved_ = -1;
	bool active_ = false;
	bool stopped_ = false;
};

}
