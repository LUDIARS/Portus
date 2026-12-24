// Domain: service-chain
#pragma once
//厳しい Json の読み取り。最初の誤りだけを残し、その後の読み取りは空の値を返して続ける
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "portus/json.hpp"

namespace portus::chain_detail {

inline constexpr std::int64_t kMaxInteger = (std::int64_t{ 1 } << 53) - 1;

//読み取りの間で共有する、最初の誤り
class Problem {
public:
	void set(std::string_view path, std::string_view reason);
	bool empty() const { return text_.empty(); }
	std::string take() { return std::move(text_); }

private:
	std::string text_;
};

//map 1 つの読み取り。known に無い key があれば誤りにする
class Fields {
public:
	Fields(const Json& json, std::string path, std::initializer_list<std::string_view> known, Problem& problem);

	using TextRule = bool (*)(std::string_view);
	std::string text(std::string_view key, TextRule rule);				//必須
	std::string optional_text(std::string_view key, TextRule rule);		//無ければ空
	std::int64_t integer(std::string_view key, std::int64_t least, std::int64_t most);
	std::optional<std::int64_t> optional_integer(std::string_view key, std::int64_t least, std::int64_t most);
	bool boolean(std::string_view key);
	std::optional<std::int64_t> optional_time(std::string_view key);	//YYYY-MM-DDThh:mm:ss.sssZ
	std::optional<Json> optional_map(std::string_view key);
	const Json* find(std::string_view key) const { return json_.find(key); }
	const Json& required(std::string_view key);
	std::string path_of(std::string_view key) const;
	void fail(std::string_view key, std::string_view reason) { problem_.set(path_of(key), reason); }

	template <class E>
	E named(std::string_view key, std::optional<E> (*find_by_name)(std::string_view), E fallback) {
		const Json& value = required(key);
		const auto found = value.is_string() ? find_by_name(value.as_string()) : std::nullopt;
		if (!found) fail(key, "not a known name");
		return found.value_or(fallback);
	}

private:
	const Json& json_;
	std::string path_;
	Problem& problem_;
};

}
