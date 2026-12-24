// Domain: observability
#include "vestigium_paths.hpp"

#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>

#include "ecmascript_blank.hpp"
#include "portus/vestigium.hpp"

namespace portus {

namespace {

constexpr std::size_t kServiceCodeMaxBytes = 64;

bool is_code_head(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

}

std::optional<std::string> normalize_vestigium_service_code(std::string_view code) {
	if (code.empty() || code.size() > kServiceCodeMaxBytes) return std::nullopt;
	std::string out;
	out.reserve(code.size());
	for (const char c : code) {
		const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
		const bool allowed = is_code_head(lower) || (!out.empty() && (lower == '_' || lower == '-'));
		if (!allowed) return std::nullopt;
		out.push_back(lower);
	}
	return out;
}

namespace detail {

namespace {

#ifdef _WIN32
constexpr const wchar_t* kLogsDirEnv = L"VESTIGIUM_LOGS_DIR";
#else
constexpr const char* kLogsDirEnv = "VESTIGIUM_LOGS_DIR";
#endif

std::optional<std::filesystem::path> env_path() {
#ifdef _WIN32
	//ワイド文字のまま読む (narrow の getenv は ANSI コードページで、日本語のパスが化ける)
	wchar_t* buffer = nullptr;
	std::size_t length = 0;
	const errno_t error = _wdupenv_s(&buffer, &length, kLogsDirEnv);
	const std::unique_ptr<wchar_t, decltype(&std::free)> value(buffer, &std::free);
	if (error != 0 || !value) return std::nullopt;
	return std::filesystem::path(std::wstring(value.get()));
#else
	const char* value = std::getenv(kLogsDirEnv);
	if (!value) return std::nullopt;
	return std::filesystem::path(std::string(value));
#endif
}

std::filesystem::path utf8_to_path(std::string_view text) {
	try {
		return std::filesystem::path(std::u8string(text.begin(), text.end()));
	} catch (const std::system_error&) {
		throw std::invalid_argument("VestigiumSink logs_dir is not valid UTF-8");
	}
}

//path.resolve と同じく絶対パスにして . と .. を畳む。作業ディレクトリが取れなければ相対のまま
std::filesystem::path absolute_normal(const std::filesystem::path& path) {
	std::error_code error;
	const std::filesystem::path absolute = std::filesystem::absolute(path, error);
	return (error ? path : absolute).lexically_normal();
}

}

std::filesystem::path resolve_vestigium_logs_dir(std::string_view explicit_dir) {
	//JavaScript の trim と同じく、ECMAScript の空白 (U+00A0・U+3000・U+FEFF・U+2028 なども) だけなら指定が無いものとする。
	//  環境変数は Windows では UTF-16、他では UTF-8 (Node の process.env と同じ読み方) で判定する
	if (!is_ecmascript_blank(explicit_dir)) return absolute_normal(utf8_to_path(explicit_dir));
	if (const auto configured = env_path(); configured && !is_ecmascript_blank(configured->native())) return absolute_normal(*configured);
	return absolute_normal(std::filesystem::path("logs"));
}

}

}
