// Domain: observability
#pragma once
//JavaScript の text.trim().length === 0 と同じ「空白だけか」の判定 (Vestigium の resolveLogsDir を再現するのに使う)。
//  段階 0 の P1 (ECMAScript の空白 trim) が入ったら、そちらへ置き換える
#include <string_view>

namespace portus::detail {

//ECMAScript の WhiteSpace (TAB VT FF SP NBSP ZWNBSP と Unicode の Zs) と LineTerminator (LF CR LS PS)。
//  String.prototype.trim が落とす文字と同じ (U+0085 と U+180E は含まない)
bool is_ecmascript_space(char32_t c);

//UTF-8 の text が ECMAScript の空白だけか (空も真)。不正な並びは空白ではない (JavaScript の文字列にすると U+FFFD になる)
bool is_ecmascript_blank(std::string_view utf8);

//ワイド文字 (Windows は UTF-16) の text が ECMAScript の空白だけか (空も真)。
//  空白はすべて BMP にあるので 1 単位ずつ見る (サロゲートは空白ではない)
bool is_ecmascript_blank(std::wstring_view wide);

}
