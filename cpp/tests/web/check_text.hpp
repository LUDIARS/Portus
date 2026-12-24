// Domain: web-source
#pragma once
//文字列の比べ方。食い違ったら両方の値を出す
#include <string>

#include "test.hpp"

#define CHECK_STR(a, b) \
	do { \
		const std::string check_a_ = (a); \
		const std::string check_b_ = (b); \
		if (check_a_ != check_b_) testing::report_failure(__FILE__, __LINE__, #a " == " #b " (got \"" + check_a_ + "\", want \"" + check_b_ + "\")"); \
	} while (0)
