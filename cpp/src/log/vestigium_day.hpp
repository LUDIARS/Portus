// Domain: observability
#pragma once
//Vestigium のファイル名に使う UTC の暦日 (1970-01-01 からの日数) の計算
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace portus::detail {

constexpr std::int64_t kDayMs = 24LL * 60 * 60 * 1000;

std::int64_t utc_day_number(std::int64_t epoch_ms);	//負の時刻も切り下げる
std::int64_t days_from_civil(std::int64_t year, unsigned month, unsigned day);	//month は 1〜12
std::string day_label(std::int64_t day_number);	//YYYY-MM-DD

//^(\d{4})-(\d{2})-(\d{2})\.jsonl(\.gz)?$ の名前の日付。年・月・日のどれかが 0 なら空。
//  範囲外の月・日は Date.UTC と同じく繰り上げる (13 月は翌年 1 月、1 月 32 日は 2 月 1 日)
std::optional<std::int64_t> vestigium_file_day(std::string_view name);

}
