// Domain: observability
#pragma once
//日別ログの追記先。1 行を OS の追記 1 回で書くので、同じファイルへ別のプロセスや別の出力先が並行して書いても行が混ざらない。
//  途中で切れた行が末尾に残っていれば、次の行の前に改行を足して区切る
#include <filesystem>
#include <string_view>
#include <system_error>

#include "append_handle.hpp"

namespace portus::detail {

//Thread-compatible (同じインスタンスを複数のスレッドから同時に触らない)
class AppendFile {
public:
	AppendFile() = default;
	~AppendFile();
	AppendFile(const AppendFile&) = delete;
	AppendFile& operator=(const AppendFile&) = delete;

	//開いていたものを閉じてから path を追記専用で開く (open_append_handle)。失敗の理由を返す。
	//  ファイルが空でなく改行で終わっていなければ (書き込みの失敗や書き手の異常終了で行が途中で切れた)、次の write で改行を前に足す
	[[nodiscard]] std::error_code open(const std::filesystem::path& path);
	//bytes (1 行) を 1 回の追記で書く。前に足す改行も同じ 1 回に含める。バッファしない
	[[nodiscard]] std::error_code write(std::string_view bytes);
	void close();
	bool is_open() const { return handle_ != kNoAppendHandle; }

private:
	AppendHandle handle_ = kNoAppendHandle;
	bool needs_newline_ = false;
};

}
