// Domain: foundation-runtime
#include "read_float.hpp"

#include <version>

//浮動小数まで揃った <charconv> は __cpp_lib_to_chars を定義する (libstdc++ 11 以降、MSVC)。libc++ は定義しない
#ifndef __cpp_lib_to_chars
#include <clocale>
#include <cmath>
#include <cstdlib>
#include <locale.h>
#include <string>
#include <system_error>
#ifdef __APPLE__
#include <xlocale.h>
#endif
#endif

namespace portus::detail {

#ifdef __cpp_lib_to_chars

std::from_chars_result read_float(std::string_view text, double& value, std::chars_format format) {
	return std::from_chars(text.data(), text.data() + text.size(), value, format);
}

#else

namespace {

//小数点を '.' に固定する "C" ロケール。プロセスの終わりまで使うので解放しない
locale_t c_locale() {
	static const locale_t locale = newlocale(LC_ALL_MASK, "C", static_cast<locale_t>(nullptr));
	return locale;
}

}

std::from_chars_result read_float(std::string_view text, double& value, std::chars_format format) {
	const locale_t locale = c_locale();
	if (locale == static_cast<locale_t>(nullptr)) return { text.data(), std::errc::not_enough_memory };
	//strtod は NUL 終端を求め、16 進は "0x" で見分ける
	const std::string_view prefix = format == std::chars_format::hex ? "0x" : "";
	std::string copy;
	copy.reserve(prefix.size() + text.size());
	copy.append(prefix).append(text);
	char* end = nullptr;
	const double read = strtod_l(copy.c_str(), &end, locale);
	const auto used = static_cast<std::size_t>(end - copy.c_str());
	if (used <= prefix.size()) return { text.data(), std::errc::invalid_argument };
	const char* const stopped = text.data() + (used - prefix.size());
	//字句に inf は無いので、無限大は桁あふれ。0 は、仮数に 0 でない桁があれば下へのあふれ
	//  (非正規化数にも ERANGE が付くので、errno では見分けない)
	if (std::isinf(read)) return { stopped, std::errc::result_out_of_range };
	if (read == 0) {
		const std::string_view mantissa = text.substr(0, format == std::chars_format::hex ? text.size() : text.find_first_of("eE"));
		if (mantissa.find_first_not_of("-0.") != std::string_view::npos) return { stopped, std::errc::result_out_of_range };
	}
	value = read;
	return { stopped, std::errc() };
}

#endif

}
