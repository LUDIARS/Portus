// Domain: observability
//追記専用ハンドル。OS ごとの実装を 1 つの #if で分ける (Windows: CreateFileW + FILE_APPEND_DATA、POSIX: open + O_APPEND)
#include "append_handle.hpp"

#include <algorithm>
#include <cstddef>

#if defined(_WIN32)

#include <windows.h>

namespace portus::detail {

namespace {

constexpr std::size_t kMaxChunk = std::size_t{ 1 } << 30;	//WriteFile 1 回の長さ (DWORD に収める)

std::error_code last_error() { return { static_cast<int>(GetLastError()), std::system_category() }; }

// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows の HANDLE と、ヘッダに出す整数型の持ち方との変換 (§C2.5)
HANDLE to_native(AppendHandle handle) { return reinterpret_cast<HANDLE>(handle); }

}

std::error_code open_append_handle(const std::filesystem::path& path, AppendHandle& out) {
	out = kNoAppendHandle;
	if (path.native().find(L'\0') != std::wstring::npos) return std::make_error_code(std::errc::invalid_argument);
	//FILE_WRITE_DATA を持たず FILE_APPEND_DATA だけで開くと、WriteFile はファイルの位置を見ずに常に末尾へ書く
	//  (Node の fs.createWriteStream(flags 'a') が使う libuv の O_APPEND と同じ)。UCRT の "ab" は GENERIC_WRITE で開き、
	//  書くたびに末尾へ seek してから書くので、同じファイルへの他の書き手と同じ位置に書いて行を上書きしうる。
	//  セキュリティ属性を渡さないので、ハンドルは子プロセスへ継承されない
	const HANDLE handle = CreateFileW(path.c_str(), FILE_APPEND_DATA | SYNCHRONIZE,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handle == INVALID_HANDLE_VALUE) return last_error();
	// NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Windows の HANDLE と、ヘッダに出す整数型の持ち方との変換 (§C2.5)
	out = reinterpret_cast<AppendHandle>(handle);
	return {};
}

std::error_code write_append_handle(AppendHandle handle, std::string_view bytes) {
	if (handle == kNoAppendHandle) return std::make_error_code(std::errc::bad_file_descriptor);
	while (!bytes.empty()) {
		const auto chunk = static_cast<DWORD>(std::min(bytes.size(), kMaxChunk));
		DWORD written = 0;
		if (!WriteFile(to_native(handle), bytes.data(), chunk, &written, nullptr)) return last_error();
		if (written == 0) return std::make_error_code(std::errc::io_error);
		bytes.remove_prefix(written);
	}
	return {};
}

void close_append_handle(AppendHandle handle) {
	if (handle != kNoAppendHandle) CloseHandle(to_native(handle));
}

}

#elif defined(__unix__) || defined(__APPLE__)

#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

namespace portus::detail {

namespace {

constexpr std::size_t kMaxChunk = std::size_t{ 1 } << 30;	//write 1 回の長さ (ssize_t に収める。Linux は 0x7ffff000 で切る)

std::error_code last_errno() { return { errno, std::generic_category() }; }

}

std::error_code open_append_handle(const std::filesystem::path& path, AppendHandle& out) {
	out = kNoAppendHandle;
	if (path.native().find('\0') != std::string::npos) return std::make_error_code(std::errc::invalid_argument);
	int fd = -1;
	do {
		//O_APPEND: 末尾へ移ってから書くことを OS が write ごとに不可分に行う。stdio を通さないので 1 行が複数の write に割れない。
		//  O_CLOEXEC: 子プロセスへ継承しない。0666 は Node の fs.createWriteStream の既定と同じ (umask を通る)
		fd = ::open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0666);
	} while (fd < 0 && errno == EINTR);
	if (fd < 0) return last_errno();
	out = fd;
	return {};
}

std::error_code write_append_handle(AppendHandle handle, std::string_view bytes) {
	if (handle == kNoAppendHandle) return std::make_error_code(std::errc::bad_file_descriptor);
	const int fd = static_cast<int>(handle);
	while (!bytes.empty()) {
		const ssize_t written = ::write(fd, bytes.data(), std::min(bytes.size(), kMaxChunk));
		if (written < 0) {
			if (errno == EINTR) continue;
			return last_errno();
		}
		if (written == 0) return std::make_error_code(std::errc::io_error);
		bytes.remove_prefix(static_cast<std::size_t>(written));
	}
	return {};
}

void close_append_handle(AppendHandle handle) {
	if (handle != kNoAppendHandle) ::close(static_cast<int>(handle));
}

}

#else
#error "append_handle.cpp: unsupported platform (Windows and POSIX only)"
#endif
