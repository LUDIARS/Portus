// Domain: http-server
#include "http_date.hpp"

#include <array>
#include <cstddef>
#include <cstdio>

namespace portus::detail {

namespace {

constexpr std::int64_t kMsPerDay = 86400000;

struct CivilDate {
	std::int64_t year;
	unsigned month;	//1..12
	unsigned day;	//1..31
};

//負の値も過去側へ丸める除算
std::int64_t floor_div(std::int64_t value, std::int64_t divisor) {
	const std::int64_t q = value / divisor;
	return (value % divisor != 0 && value < 0) ? q - 1 : q;
}

//1970-01-01 からの日数を先発グレゴリオ暦の年月日にする (H. Hinnant の civil_from_days)
CivilDate civil_from_days(std::int64_t days) {
	const std::int64_t z = days + 719468;
	const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const std::int64_t doe = z - era * 146097;
	const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const std::int64_t mp = (5 * doy + 2) / 153;
	const std::int64_t day = doy - (153 * mp + 2) / 5 + 1;
	const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
	return { yoe + era * 400 + (month <= 2 ? 1 : 0), static_cast<unsigned>(month), static_cast<unsigned>(day) };
}

}

std::string http_date(std::int64_t epoch_ms) {
	static constexpr std::array<const char*, 7> kWeekdays = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
	static constexpr std::array<const char*, 12> kMonths = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

	const std::int64_t days = floor_div(epoch_ms, kMsPerDay);
	const std::int64_t ms_of_day = epoch_ms - days * kMsPerDay;
	const std::int64_t seconds_of_day = ms_of_day / 1000;
	const CivilDate date = civil_from_days(days);
	//1970-01-01 は木曜 (日曜 = 0 で 4)
	const std::int64_t weekday = days + 4 - floor_div(days + 4, 7) * 7;

	const std::int64_t year = date.year;
	const char* sign = year < 0 ? "-" : "";
	const unsigned long long abs_year = year < 0 ? 0ULL - static_cast<unsigned long long>(year) : static_cast<unsigned long long>(year);
	char buf[64];
	std::snprintf(buf, sizeof(buf), "%s, %02u %s %s%04llu %02d:%02d:%02d GMT",
		kWeekdays[static_cast<std::size_t>(weekday)], date.day, kMonths[date.month - 1], sign, abs_year,
		static_cast<int>(seconds_of_day / 3600), static_cast<int>(seconds_of_day / 60 % 60), static_cast<int>(seconds_of_day % 60));
	return buf;
}

}
