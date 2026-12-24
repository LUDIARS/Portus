// Domain: web-source
#pragma once
//大文字から小文字への表 (js/lower_case.cpp だけが使う)。first から last まで step おきの文字に delta を足すと小文字になる
#include <cstddef>
#include <cstdint>
#include <iterator>

namespace portus::web::js {

struct LowerCaseRun {
	std::uint32_t first;
	std::uint32_t last;
	std::uint32_t step;
	std::int32_t delta;
};

//first の順
extern const LowerCaseRun kLowerCaseRuns[];
extern const std::size_t kLowerCaseRunCount;

}
