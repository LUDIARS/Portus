// Domain: observability
#include "vestigium_day.hpp"

#include <cstdio>

namespace portus::detail {

namespace {

struct CivilDate {
	std::int64_t year;
	unsigned month;
	unsigned day;
};

//H. Hinnant の暦日の算法。gmtime を使わないので、どの処理系でも同じ瞬間に同じ日付を付ける
CivilDate civil_from_days(std::int64_t days) {
	days += 719468;
	const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
	const auto doe = static_cast<unsigned>(days - era * 146097);
	const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const unsigned mp = (5 * doy + 2) / 153;
	const unsigned day = doy - (153 * mp + 2) / 5 + 1;
	const unsigned month = mp < 10 ? mp + 3 : mp - 9;
	return { static_cast<std::int64_t>(yoe) + era * 400 + (month <= 2 ? 1 : 0), month, day };
}

std::optional<unsigned> digits(std::string_view text) {
	unsigned value = 0;
	for (const char c : text) {
		if (c < '0' || c > '9') return std::nullopt;
		value = value * 10 + static_cast<unsigned>(c - '0');
	}
	return value;
}

}

std::int64_t utc_day_number(std::int64_t epoch_ms) {
	return epoch_ms >= 0 ? epoch_ms / kDayMs : -((-(epoch_ms + 1)) / kDayMs) - 1;
}

std::int64_t days_from_civil(std::int64_t year, unsigned month, unsigned day) {
	const std::int64_t y = year - (month <= 2 ? 1 : 0);
	const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
	const auto yoe = static_cast<unsigned>(y - era * 400);
	const unsigned doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
	const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

std::string day_label(std::int64_t day_number) {
	const CivilDate date = civil_from_days(day_number);
	char buffer[64];
	std::snprintf(buffer, sizeof buffer, "%04lld-%02u-%02u", static_cast<long long>(date.year), date.month, date.day);
	return buffer;
}

std::optional<std::int64_t> vestigium_file_day(std::string_view name) {
	constexpr std::string_view kJsonl = ".jsonl";
	constexpr std::string_view kGz = ".jsonl.gz";
	const std::string_view suffix = name.size() > 10 ? name.substr(10) : std::string_view();
	if (suffix != kJsonl && suffix != kGz) return std::nullopt;
	if (name[4] != '-' || name[7] != '-') return std::nullopt;
	const auto year = digits(name.substr(0, 4));
	const auto month = digits(name.substr(5, 2));
	const auto day = digits(name.substr(8, 2));
	if (!year || !month || !day || *year == 0 || *month == 0 || *day == 0) return std::nullopt;

	//Date.UTC(y, m - 1, d) と同じ日にする: 0〜99 年は 1900 年代、範囲外の月・日は繰り上げ
	const std::int64_t full_year = *year <= 99 ? 1900 + static_cast<std::int64_t>(*year) : static_cast<std::int64_t>(*year);
	const unsigned month_index = *month - 1;
	const std::int64_t first = days_from_civil(full_year + month_index / 12, month_index % 12 + 1, 1);
	return first + static_cast<std::int64_t>(*day) - 1;
}

}
