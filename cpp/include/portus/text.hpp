// Domain: foundation-runtime
#pragma once
//Node (JavaScript) と同じ結果を出す文字列の部品。Node から移すサービスが応答・署名対象の値を揃えるために使う
//  バイト列は std::string / std::string_view (UTF-8) で持つ
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace portus {

//ECMAScript の Date Time String Format (Date.parse が ISO 文字列として読む形) を UNIX エポックのミリ秒にする (厳密版)
//  受ける形: YYYY / YYYY-MM / YYYY-MM-DD (UTC として読む)、またはそのどれかに THH:mm[:ss[.小数]] と Z か ±HH:mm を続けたもの
//  年は 4 桁か、符号付き 6 桁の拡張年 (-000000 は不可)。小数秒は 1 桁以上を受け、ミリ秒未満は切り捨てる
//  日は 1〜31 を受け、月の長さを超えた分は翌月へ繰り越す (V8 と同じ)。24:00 は分・秒・ミリ秒が 0 のときだけ受け、翌日 0 時になる
//  オフセットの無い日時 (JS は実行環境の地方時として読む) は nullopt。地方時として読むときは下の多重定義を使う
//  小文字の t / z、V8 独自の書式は受けない。結果が ±8.64e15 ms を超えるものも nullopt
std::optional<std::int64_t> parse_iso8601_ms(std::string_view text);

//地方時を UTC にする関数。wall_ms は書かれた日付と時刻を UTC とみなしたミリ秒 (オフセットを引く前の値)
//  戻り値は UTC のミリ秒。その地方時が表せない (変換できない) なら nullopt
using LocalTimeToUtc = std::function<std::optional<std::int64_t>(std::int64_t wall_ms)>;

//上と同じ形を受け、オフセットの無い日時 (THH:mm… の後に Z も ±HH:mm も無いもの) だけを local_to_utc で地方時として読む (ECMAScript と同じ)
//  日付だけの形とオフセット付きの形には local_to_utc を呼ばない。local_to_utc が空なら厳密版と同じ
//  wall_ms が ±(8.64e15 + 10 日) を超えれば local_to_utc を呼ばずに nullopt。変換後の値も ±8.64e15 ms を超えれば nullopt
std::optional<std::int64_t> parse_iso8601_ms(std::string_view text, const LocalTimeToUtc& local_to_utc);

//JS の Number(string)。NaN になる文字列は nullopt。Infinity と桁あふれは ±無限大 (呼び出し側で有限か見る)
//  前後の ECMAScript の空白 (ecma_trim と同じ集合) を除き、空なら 0
//  0x / 0X + 16 進、0o / 0O + 8 進、0b / 0B + 2 進 (符号・小数は不可) は整数として読む
//  他は [+-]? の後に Infinity、数字+ ('.' 数字*)? 指数?、'.' 数字+ 指数? (指数は [eE][+-]?数字+)。先頭の 0 は許し、'_' 区切りは不可
//  値は最近接偶数丸めで double にする。下にあふれた値は符号付きの 0
std::optional<double> js_number(std::string_view text);

//WHATWG Encoding の UTF-8 decode。不正な列は最大部分列ごとに U+FFFD にする (TextDecoder・Buffer#toString と同じ)
//  strip_bom が真なら先頭の BOM (EF BB BF) を 1 つだけ除く (TextDecoder・Request#text の既定)。偽なら残す (Buffer#toString と同じ)
//  結果は常に妥当な UTF-8。出力の最悪長 (入力の 3 倍) が size_t に収まらない入力は std::length_error
std::string utf8_decode_lossy(std::string_view bytes, bool strip_bom = true);

//UTF-8 の文字列を JS の文字列にしたときの length (UTF-16 の符号単位数)
//  不正な列は utf8_decode_lossy と同じく U+FFFD (1 単位) として数える。先頭の BOM も 1 単位として数える
std::size_t utf16_length(std::string_view utf8);

//ECMAScript の WhiteSpace と LineTerminator (String.prototype.trim が除く文字) か
//  U+0009〜U+000D、U+0020、U+00A0、U+1680、U+2000〜U+200A、U+2028、U+2029、U+202F、U+205F、U+3000、U+FEFF
bool is_ecma_whitespace(char32_t code_point);

//String.prototype.trim。UTF-8 の両端から ECMAScript の空白を除いた範囲を返す (不正なバイトは空白とみなさない)
std::string_view ecma_trim(std::string_view utf8);

}
