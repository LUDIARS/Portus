// Domain: service-access
//portus-service-key <秘密鍵を置くファイル>
//  画面に出すのは公開鍵と指紋だけ。秘密鍵は、置いたファイルのほかには出さない
#ifdef _WIN32
#include <windows.h>
#endif

#include "make_key.hpp"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>

namespace {

constexpr int kFailed = 1;
constexpr int kWrongUse = 2;

std::string shown(const std::filesystem::path& path) {
	const std::u8string text = path.u8string();
	return std::string(text.begin(), text.end());
}

int run(const std::filesystem::path& path) {
	const std::string place = shown(std::filesystem::absolute(path));
	const service_key::MadeKey made = service_key::make_key(path);
	if (!made.problem.empty()) {
		std::fprintf(stderr, "鍵を作りませんでした: %s\n  場所: %s\n", made.problem.c_str(), place.c_str());
		return kFailed;
	}
	std::printf("秘密鍵を置きました。読めるのは、今の利用者だけです。\n  場所: %s\n\n公開鍵 (Cernere に登録する):\n%s\n指紋 (登録で返る値と見比べる):\n%s\n",
		place.c_str(), made.public_key.c_str(), made.fingerprint.c_str());
	return std::fflush(stdout) == 0 ? 0 : kFailed;
}

int guarded(int count, const std::filesystem::path& path) {
	if (count != 2 || path.empty() || shown(path).starts_with('-')) {
		std::fputs("使い方: portus-service-key <秘密鍵を置くファイル>\n", stderr);
		return kWrongUse;
	}
	try {
		return run(path);
	} catch (const std::exception& error) {
		std::fprintf(stderr, "鍵を作れませんでした: %s\n", error.what());
		return kFailed;
	}
}

}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
	//端末の文字コードは、終わったら元に戻す
	const UINT before = GetConsoleOutputCP();
	SetConsoleOutputCP(CP_UTF8);
	const int code = guarded(argc, argc > 1 ? argv[1] : L"");
	SetConsoleOutputCP(before);
	return code;
}
#else
int main(int argc, char** argv) {
	return guarded(argc, argc > 1 ? argv[1] : "");
}
#endif
