// Domain: observability
#include "append_file.hpp"

#include <lorica/checked_size.hpp>

#include <fstream>
#include <string>

namespace portus::detail {

namespace {

//ファイルが空でなく、最後のバイトが改行でないか。読めなければ偽 (改行を足さない)
bool ends_mid_line(const std::filesystem::path& path) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) return false;
	const std::streamoff size = in.tellg();
	if (size <= 0) return false;
	in.seekg(size - 1);
	char last = '\n';
	return in.get(last) && last != '\n';
}

}

AppendFile::~AppendFile() { close(); }

std::error_code AppendFile::open(const std::filesystem::path& path) {
	close();
	AppendHandle handle = kNoAppendHandle;
	const std::error_code error = open_append_handle(path, handle);
	if (error) return error;
	handle_ = handle;
	//途中で切れた行に次の行がつながると、読む側は両方を捨てる。改行で区切れば失うのは切れた行だけになる
	//  (他の書き手が書いている最中に見て余分な改行を足しても、空行は Vestigium の reader が読み飛ばす)
	needs_newline_ = ends_mid_line(path);
	return {};
}

std::error_code AppendFile::write(std::string_view bytes) {
	if (!is_open()) return std::make_error_code(std::errc::bad_file_descriptor);
	if (!needs_newline_) return write_append_handle(handle_, bytes);

	const auto size = lorica::checked_add(bytes.size(), std::size_t{ 1 });
	if (!size) return std::make_error_code(std::errc::value_too_large);
	std::string separated;
	separated.reserve(*size);
	separated.push_back('\n');
	separated.append(bytes);
	const std::error_code error = write_append_handle(handle_, separated);
	if (!error) needs_newline_ = false;
	return error;
}

void AppendFile::close() {
	close_append_handle(handle_);
	handle_ = kNoAppendHandle;
	needs_newline_ = false;
}

}
