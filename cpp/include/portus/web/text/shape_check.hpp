// Domain: web-source
#pragma once
//外から来た JSON の形を確かめる。間違いの知らせは、Node 版が使う部品 (zod 4) と同じ項目・同じ文・同じ順にする
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "portus/json.hpp"

namespace portus::web::js {

//調べる値と、その居場所。親を指しているので、子を調べ終えるまで親を残しておく
class Spot {
public:
	explicit Spot(const portus::Json& root) : value_(&root) {}

	[[nodiscard]] Spot key(std::string_view name) const { return Spot(*this, portus::Json(name), value_->find(name)); }
	[[nodiscard]] Spot item(std::size_t index) const { return Spot(*this, portus::Json(index), &value_->items()[index]); }

	[[nodiscard]] const portus::Json* value() const { return value_; }		//無ければ nullptr (undefined)
	[[nodiscard]] bool is_null() const { return value_ != nullptr && value_->is_null(); }
	[[nodiscard]] portus::Json::Array path() const;

private:
	Spot(const Spot& parent, portus::Json name, const portus::Json* value) : parent_(&parent), name_(std::move(name)), value_(value) {}

	const Spot* parent_ = nullptr;
	portus::Json name_;
	const portus::Json* value_;
};

struct TextLength {
	std::size_t min = 0;
	std::size_t max = (std::numeric_limits<std::size_t>::max)();
	bool is_trimmed = false;		//前後の空白を落としてから数え、落とした文字列を返す
};

struct NumberRule {
	bool is_integer = false;
	std::optional<double> above = {};		//これより大きい
	std::optional<double> min = {};
	std::optional<double> max = {};
};

//どの関数も、正しければその値を、違えば間違いを足して null を返す。null を許す項目は、呼ぶ前に Spot::is_null で分ける
class ShapeChecker {
public:
	portus::Json text(const Spot& at, TextLength length = {});
	portus::Json number(const Spot& at, const NumberRule& rule);
	portus::Json boolean(const Spot& at);
	portus::Json literal(const Spot& at, const portus::Json& only);
	portus::Json choice(const Spot& at, std::initializer_list<std::string_view> options);
	portus::Json choice(const Spot& at, std::span<const std::string_view> options);
	portus::Json date(const Spot& at);				//"2026-01-02"。暦に無い日は断る
	portus::Json utc_time(const Spot& at);			//"2026-01-02T03:04:05.678Z"
	portus::Json web_url(const Spot& at, const char* refusal);		//http(s)。前後の空白と、中の改行とタブは落とす
	[[nodiscard]] bool object(const Spot& at);
	[[nodiscard]] bool array(const Spot& at);

	//ここに無い決まりの間違い。issue は "path" と "message" の前に並ぶ項目
	void add(portus::Json::Object issue, const Spot& at, std::string message);

	[[nodiscard]] bool passed() const { return issues_.empty(); }
	[[nodiscard]] const portus::Json::Array& issues() const { return issues_; }		//ZodError の issues
	//ZodError の message
	[[nodiscard]] std::string message() const;

private:
	void add_wrong_type(const char* expected, const Spot& at);
	void check_length(std::size_t length, const TextLength& allowed, std::string_view origin, std::string_view unit, const Spot& at);

	portus::Json::Array issues_;
};

}
