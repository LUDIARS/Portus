// Domain: foundation-runtime
#pragma once
//JSON 値。出力は JavaScript の JSON.stringify と同じ形にし、解析は深さ・大きさ・値の数に上限を持てる
//オブジェクトは書いた順を保つ (出力だけは JS と同じく配列添字の形のキーを先に並べる)
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace lorica {
class input_budget;	//<lorica/input_budget.hpp>。予算を渡す呼び出し側が読み込む
}

namespace portus {

class JsonError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

//JsonLimitError が掛かった上限。応答の振り分けは呼び出し側が決める (本文の長さだけを 413 にするなど)
enum class JsonLimit {
	bytes,	//JsonParseLimits::max_bytes (本文の長さ。解析の前に見る)
	values,	//JsonParseLimits::max_values
	depth,	//JsonParseLimits::max_depth、または予算の深さ (permits_depth)
	budget,	//予算 (lorica::input_budget) の bytes・elements・allocations
};

//上限 (JsonParseLimits) に掛かった解析の失敗。構文の誤り (JsonError) と分け、limit() で理由を読める
//  上限は読み進めながら見るので、上限に掛かる位置より後ろの構文の誤りは報告されない
class JsonLimitError : public JsonError {
public:
	JsonLimitError(JsonLimit limit, const std::string& message) : JsonError(message), limit_(limit) {}
	JsonLimit limit() const noexcept { return limit_; }

private:
	JsonLimit limit_;
};

inline constexpr std::size_t kJsonDefaultMaxDepth = 64;

//文字列の中の対にならないサロゲート (U+D800 のエスケープの後ろに低位が無い、単独の U+DC00 など) の扱い
enum class JsonLoneSurrogate {
	replace,	//U+FFFD に置き換える (従来どおり。結果は妥当な UTF-8)
	keep,		//WTF-8 の 3 バイト (ED A0 80〜ED BF BF) で残す。dump・json_quote は JSON.stringify と同じく u 形式 (小文字の udxxx) で出し直す
};

//Json::parse の上限と、対にならないサロゲートの扱い。既定は従来の Json::parse(text) と同じ (深さ 64、他は上限なし、U+FFFD)
//  深さは根を 0 とする絶対値。値の数は null・真偽値・数値・文字列・配列・オブジェクトを 1 個ずつ数え、キーは数えない
//  budget を渡すと、文字列・配列とオブジェクトの置き場・キーの索引を確保する前にその大きさを計上し (spec/feature/json-stringify.md)、深さも permits_depth で確かめる
struct JsonParseLimits {
	std::size_t max_bytes = (std::numeric_limits<std::size_t>::max)();
	std::size_t max_values = (std::numeric_limits<std::size_t>::max)();
	std::size_t max_depth = kJsonDefaultMaxDepth;
	lorica::input_budget* budget = nullptr;	//任意。解析の間だけ使い、持ち続けない
	JsonLoneSurrogate lone_surrogates = JsonLoneSurrogate::replace;
};

class Json {
public:
	using Array = std::vector<Json>;
	using Member = std::pair<std::string, Json>;
	using Object = std::vector<Member>;

	Json() : v_(nullptr) {}
	Json(std::nullptr_t) : v_(nullptr) {}
	Json(bool b) : v_(b) {}
	Json(const char* s) : v_(std::string(s)) {}
	Json(std::string s) : v_(std::move(s)) {}
	Json(std::string_view s) : v_(std::string(s)) {}
	Json(Array a) : v_(std::move(a)) {}
	template <class T, class = std::enable_if_t<std::is_arithmetic<T>::value && !std::is_same<T, bool>::value>>
	Json(T n) : v_(static_cast<double>(n)) {}

	static Json object(std::initializer_list<Member> members = {});
	static Json array(std::initializer_list<Json> items = {});
	static Json from_members(Object members);	//キーの重複が無いことは呼び出し側が保証する

	bool is_null() const { return std::holds_alternative<std::nullptr_t>(v_); }
	bool is_bool() const { return std::holds_alternative<bool>(v_); }
	bool is_number() const { return std::holds_alternative<double>(v_); }
	bool is_string() const { return std::holds_alternative<std::string>(v_); }
	bool is_array() const { return std::holds_alternative<Array>(v_); }
	bool is_object() const { return std::holds_alternative<Object>(v_); }

	//型が違うときは既定値を返す (外部入力を読むときに例外で落とさない)
	bool as_bool(bool fallback = false) const;
	double as_number(double fallback = 0) const;
	const std::string& as_string() const;	//文字列でなければ空文字列
	const Array& items() const;				//配列でなければ空
	const Object& members() const;			//オブジェクトでなければ空 (書いた順)

	const Json* find(std::string_view key) const;	//無ければ nullptr
	const Json& at(std::string_view key) const;		//無ければ null
	void set(std::string key, Json value);			//オブジェクトでなければオブジェクトにする。同じキーは置き換え
	void push_back(Json value);						//配列でなければ配列にする

	//JSON.stringify(value) と同じ文字列。数値は ECMAScript の Number::toString、NaN・±Infinity は null
	std::string dump() const;
	static Json parse(std::string_view text, std::size_t max_depth = kJsonDefaultMaxDepth);	//失敗時 JsonError (深さの超過は JsonLimitError)
	static Json parse(std::string_view text, const JsonParseLimits& limits);	//失敗時 JsonError (上限の超過は JsonLimitError)
	//parse(text, {}) や parse(text, {131072}) は、波括弧の中身が JsonParseLimits ではなく深さの多重定義に渡ってしまう
	//  (深さ 0、または深さ 131072 で長さの上限なし)。波括弧で渡す形はここで止め、JsonParseLimits の変数か型名付きで渡させる
	static Json parse(std::string_view text, std::initializer_list<std::size_t> braced) = delete;

	bool operator==(const Json& other) const { return v_ == other.v_; }
	bool operator!=(const Json& other) const { return !(v_ == other.v_); }

private:
	std::variant<std::nullptr_t, bool, double, std::string, Array, Object> v_;
};

//文字列を JSON の文字列リテラル (引用符付き) にする。エスケープは JSON.stringify と同じ
//  引用符・バックスラッシュ・b f n r t の 1 文字エスケープ、他の 0x20 未満は u 形式 (小文字 16 進 4 桁)。0x7F と非 ASCII はそのまま
//  WTF-8 で書いたサロゲート (ED A0 80〜ED BF BF) は、高位と低位が並べば 1 文字の UTF-8 に、単独なら u 形式 (小文字の udxxx) にする
std::string json_quote(std::string_view s);

}
