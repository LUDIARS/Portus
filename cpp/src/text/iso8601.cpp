// Domain: foundation-runtime
#include "portus/text.hpp"

#include "../core/civil_date.hpp"

namespace portus {

namespace {

using detail::kMaxTimeMs;
using detail::kMsPerDay;

constexpr std::int64_t kMsPerMinute = 60000;
//地方時を UTC にする前の値の上限。どの時刻帯のオフセット (1 日未満) を引いても TimeClip の判定に間に合う幅を足す
//  変換関数へ桁のあふれうる値を渡さないための関門で、最終的な範囲は変換後の TimeClip で決まる
constexpr std::int64_t kMaxWallMs = kMaxTimeMs + 10 * kMsPerDay;

//前から 1 回だけ読む。読めなかった部分は消費しない
class Cursor {
public:
	explicit Cursor(std::string_view text) : text_(text) {}

	bool done() const { return pos_ == text_.size(); }

	bool take(char c) {
		if (pos_ >= text_.size() || text_[pos_] != c) return false;
		++pos_;
		return true;
	}

	//ちょうど n 桁の 10 進数
	std::optional<int> digits(std::size_t n) {
		if (text_.size() - pos_ < n) return std::nullopt;
		int value = 0;
		for (std::size_t i = 0; i < n; ++i) {
			const char c = text_[pos_ + i];
			if (c < '0' || c > '9') return std::nullopt;
			value = value * 10 + (c - '0');
		}
		pos_ += n;
		return value;
	}

	//小数秒。V8 は 3 桁に限らず 1 桁以上を読み、先頭 3 桁をミリ秒にする
	std::optional<int> fraction_ms() {
		std::size_t count = 0;
		int ms = 0;
		while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
			if (count < 3) ms = ms * 10 + (text_[pos_] - '0');
			++count;
			++pos_;
		}
		if (count == 0) return std::nullopt;
		for (; count < 3; ++count) ms *= 10;
		return ms;
	}

private:
	std::string_view text_;
	std::size_t pos_ = 0;
};

//書かれた日時と、それをどう UTC にするか
struct ParsedDateTime {
	std::int64_t wall_ms;	//書かれた日付と時刻を UTC とみなしたミリ秒
	bool is_local;			//時刻はあるがオフセットが無い (ECMAScript は地方時として読む)
};

std::optional<std::int64_t> parse_year(Cursor& in) {
	int sign = 0;
	if (in.take('+')) sign = 1;
	else if (in.take('-')) sign = -1;
	const auto value = in.digits(sign == 0 ? 4 : 6);
	if (!value) return std::nullopt;
	if (sign < 0 && *value == 0) return std::nullopt;	//-000000 は ECMAScript が拒否する
	return static_cast<std::int64_t>(sign < 0 ? -*value : *value);
}

//±HH:mm を分にする。Z は 0。どちらも無ければ空 (地方時)。形が崩れていれば false
bool parse_offset_minutes(Cursor& in, std::optional<std::int64_t>& out) {
	out.reset();
	if (in.take('Z')) {
		out = 0;
		return true;
	}
	int sign = 0;
	if (in.take('+')) sign = 1;
	else if (in.take('-')) sign = -1;
	if (sign == 0) return true;
	const auto hours = in.digits(2);
	if (!hours || !in.take(':')) return false;
	const auto minutes = in.digits(2);
	if (!minutes || *hours > 23 || *minutes > 59) return false;
	out = static_cast<std::int64_t>(sign * (*hours * 60 + *minutes));
	return true;
}

std::optional<ParsedDateTime> parse_date_time(std::string_view text) {
	Cursor in(text);
	const auto year = parse_year(in);
	if (!year) return std::nullopt;

	int month = 1;
	int day = 1;
	if (in.take('-')) {
		const auto m = in.digits(2);
		if (!m) return std::nullopt;
		month = *m;
		if (in.take('-')) {
			const auto d = in.digits(2);
			if (!d) return std::nullopt;
			day = *d;
		}
	}
	if (month < 1 || month > 12 || day < 1 || day > 31) return std::nullopt;

	int hour = 0;
	int minute = 0;
	int second = 0;
	int ms = 0;
	std::optional<std::int64_t> offset_minutes = 0;	//日付だけの形は UTC
	if (!in.done()) {
		if (!in.take('T')) return std::nullopt;
		const auto h = in.digits(2);
		if (!h || !in.take(':')) return std::nullopt;
		const auto mi = in.digits(2);
		if (!mi) return std::nullopt;
		hour = *h;
		minute = *mi;
		if (in.take(':')) {
			const auto s = in.digits(2);
			if (!s) return std::nullopt;
			second = *s;
			if (in.take('.')) {
				const auto f = in.fraction_ms();
				if (!f) return std::nullopt;
				ms = *f;
			}
		}
		if (!parse_offset_minutes(in, offset_minutes) || !in.done()) return std::nullopt;
		if (hour > 24 || minute > 59 || second > 59) return std::nullopt;
		if (hour == 24 && (minute != 0 || second != 0 || ms != 0)) return std::nullopt;
	}

	//ECMAScript の MakeDay と同じく、月の 1 日に (日 - 1) を足す。月の長さを超えた日は翌月へ繰り越す
	const std::int64_t days = detail::days_from_civil(*year, month, 1) + (day - 1);
	const std::int64_t time_of_day = ((static_cast<std::int64_t>(hour) * 60 + minute) * 60 + second) * 1000 + ms;
	const std::int64_t wall = days * kMsPerDay + time_of_day;
	if (!offset_minutes) return ParsedDateTime{ wall, true };
	return ParsedDateTime{ wall - *offset_minutes * kMsPerMinute, false };
}

std::optional<std::int64_t> time_clip(std::int64_t value) {
	if (value > kMaxTimeMs || value < -kMaxTimeMs) return std::nullopt;
	return value;
}

}

std::optional<std::int64_t> parse_iso8601_ms(std::string_view text) {
	return parse_iso8601_ms(text, LocalTimeToUtc());
}

std::optional<std::int64_t> parse_iso8601_ms(std::string_view text, const LocalTimeToUtc& local_to_utc) {
	const auto parsed = parse_date_time(text);
	if (!parsed) return std::nullopt;
	if (!parsed->is_local) return time_clip(parsed->wall_ms);
	//地方時の解釈は実行環境 (拠点の TZ) で値が変わるので、呼び出し側が明示したときだけ行う
	if (!local_to_utc) return std::nullopt;
	if (parsed->wall_ms > kMaxWallMs || parsed->wall_ms < -kMaxWallMs) return std::nullopt;
	const auto utc = local_to_utc(parsed->wall_ms);
	if (!utc) return std::nullopt;
	return time_clip(*utc);
}

}
