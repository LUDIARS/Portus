// Domain: foundation-runtime
#pragma once
//先発グレゴリオ暦の日付と、1970-01-01 からの日数の相互変換 (H. Hinnant の days_from_civil / civil_from_days)
//  ECMAScript の時刻と同じく閏秒を持たない。日時の解析 (text/iso8601) と整形 (iso_time) が共有する
#include <cstdint>

namespace portus::detail {

constexpr std::int64_t kMsPerDay = 86400000;
constexpr std::int64_t kMaxTimeMs = 8640000000000000;	//ECMAScript の TimeClip が受ける絶対値の上限 (±8.64e15)

struct CivilDate {
	std::int64_t year;
	int month;	//1〜12
	int day;	//1〜31
};

//y-m-d を 1970-01-01 からの日数にする。m は 1〜12、d は月の長さを超えてもよい (超えた分は日数にそのまま足される)
constexpr std::int64_t days_from_civil(std::int64_t y, int m, int d) {
	y -= m <= 2 ? 1 : 0;
	const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
	const std::int64_t yoe = y - era * 400;
	const std::int64_t shifted_month = m > 2 ? m - 3 : m + 9;
	const std::int64_t doy = (153 * shifted_month + 2) / 5 + d - 1;
	const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

//1970-01-01 からの日数 (負も可) を y-m-d にする
constexpr CivilDate civil_from_days(std::int64_t days) {
	const std::int64_t z = days + 719468;
	const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const std::int64_t doe = z - era * 146097;
	const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const std::int64_t mp = (5 * doy + 2) / 153;
	const int day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
	const int month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
	return CivilDate{ yoe + era * 400 + (month <= 2 ? 1 : 0), month, day };
}

//負の値も -∞ 方向へ切り捨てる割り算 (ECMAScript の Day(t) = floor(t / msPerDay))
constexpr std::int64_t floor_div(std::int64_t a, std::int64_t b) {
	const std::int64_t q = a / b;
	return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

}
