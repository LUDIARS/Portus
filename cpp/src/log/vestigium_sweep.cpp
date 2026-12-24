// Domain: observability
//Vestigium の保持期間の掃除 (rotator.ts の sweep を 1 サービスのディレクトリに限ったもの)
#include "portus/vestigium.hpp"

#include <string>
#include <system_error>
#include <type_traits>

#include "vestigium_day.hpp"

namespace portus {

namespace {

//ファイル名を ASCII として取り出す。ASCII 以外を含む名前は日付の名前ではないので空
//  (Windows の path::string() は ANSI コードページへの変換で例外を投げうるので使わない)
std::optional<std::string> ascii_name(const std::filesystem::path& path) {
	const std::filesystem::path file_name = path.filename();	//filename() は値で返るので、名前を読む間は手元に置く
	const auto& native = file_name.native();
	std::string out;
	out.reserve(native.size());
	for (const auto c : native) {
		using Unit = std::make_unsigned_t<std::remove_cv_t<std::remove_reference_t<decltype(c)>>>;
		const auto unit = static_cast<Unit>(c);
		if (unit >= 0x80) return std::nullopt;
		out.push_back(static_cast<char>(unit));
	}
	return out;
}

}

VestigiumSweepResult sweep_vestigium_logs(const std::filesystem::path& service_dir, int retention_days, std::int64_t now_ms) {
	VestigiumSweepResult result;
	if (retention_days <= 0) return result;

	const std::int64_t today = detail::utc_day_number(now_ms);
	const std::string today_label = detail::day_label(today);
	const std::int64_t cutoff = today - retention_days;

	std::error_code error;
	std::filesystem::directory_iterator it(service_dir, error);
	if (error) return result;
	for (const std::filesystem::directory_iterator end{}; it != end; it.increment(error)) {
		if (error) break;
		//lstat 相当で見る (Node の Dirent#isFile と同じく、リンク先が普通のファイルでもシンボリックリンクは消さない)
		const std::filesystem::file_status status = it->symlink_status(error);
		if (error || !std::filesystem::is_regular_file(status)) {
			error.clear();
			continue;
		}
		const auto name = ascii_name(it->path());
		if (!name) continue;
		const auto day = detail::vestigium_file_day(*name);
		if (!day) continue;

		++result.scanned;
		if (name->compare(0, today_label.size(), today_label) == 0 || *day >= cutoff) {
			++result.kept;
			continue;
		}
		std::error_code removed;
		if (std::filesystem::remove(it->path(), removed) && !removed) ++result.removed;
		else ++result.kept;
	}
	return result;
}

}
