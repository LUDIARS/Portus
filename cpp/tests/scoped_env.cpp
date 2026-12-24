// Domain: observability
#include "scoped_env.hpp"

#include <cstdlib>
#include <filesystem>
#include <utility>

namespace testing {

#ifdef _WIN32
namespace {
//std::filesystem::u8path は C++20 で非推奨なので、char8_t の列を経由して UTF-8 をパスにする。
std::filesystem::path utf8_path(const std::string& text) {
	return std::filesystem::path(std::u8string(text.begin(), text.end()));
}
}  //namespace
#endif

ScopedEnv::ScopedEnv(const char* name, const std::string& utf8_value) : name_(name) {
#ifdef _WIN32
	wide_name_ = utf8_path(name).wstring();
	//元の値は手元の文字列へ写して読む (CRT に確保させて free で返す形にしない)。required は終端を含む長さで、無ければ 0
	std::size_t required = 0;
	if (_wgetenv_s(&required, nullptr, 0, wide_name_.c_str()) == 0 && required > 0) {
		std::wstring value(required, L'\0');
		if (_wgetenv_s(&required, value.data(), value.size(), wide_name_.c_str()) == 0 && required > 0) {
			value.resize(required - 1);
			previous_ = std::move(value);
		}
	}
	_wputenv_s(wide_name_.c_str(), utf8_path(utf8_value).wstring().c_str());
#else
	if (const char* value = std::getenv(name)) previous_ = std::string(value);
	setenv(name, utf8_value.c_str(), 1);
#endif
}

ScopedEnv::~ScopedEnv() {
#ifdef _WIN32
	_wputenv_s(wide_name_.c_str(), previous_ ? previous_->c_str() : L"");	//空にすると消える
#else
	if (previous_) setenv(name_.c_str(), previous_->c_str(), 1);
	else unsetenv(name_.c_str());
#endif
}

}
