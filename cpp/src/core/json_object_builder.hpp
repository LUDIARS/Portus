// Domain: foundation-runtime
#pragma once
//外部入力からオブジェクトを組み立てる。同じキーは後勝ちで、最初に現れた位置に置く (JSON.parse と同じ)
//  索引はメンバーの位置を (キーのハッシュ, キー) の順に並べた木 (std::set)。ハッシュ表と違って、衝突するキーを選んで送られても
//  キー 1 個あたり O(log n) 回の比較で済む (ハッシュが同じならキーどうしを比べる)。ハッシュは節に持つので、
//  たいていの比較はメンバーを読まない。キーは写さず、比べるときだけメンバーの位置から読む
//  探すのと足すのは 1 回たどるだけで済ませる (locate の挿入位置を append_at に渡す)
#include <cstddef>
#include <functional>
#include <set>
#include <string>
#include <string_view>

#include "portus/json.hpp"

namespace portus::detail {

class JsonObjectBuilder {
	struct Entry {
		std::size_t hash;
		std::size_t at;		//メンバーの位置
	};
	struct Probe {
		std::size_t hash;
		std::string_view key;
	};
	struct Order {
		using is_transparent = void;
		const Json::Object* members;
		std::string_view key(const Entry& e) const { return (*members)[e.at].first; }
		bool operator()(const Entry& a, const Entry& b) const { return a.hash != b.hash ? a.hash < b.hash : key(a) < key(b); }
		bool operator()(const Entry& a, const Probe& b) const { return a.hash != b.hash ? a.hash < b.hash : key(a) < b.key; }
		bool operator()(const Probe& a, const Entry& b) const { return a.hash != b.hash ? a.hash < b.hash : a.key < key(b); }
	};
	using Index = std::set<Entry, Order>;

public:
	//キーの居場所。既にあればその値 (existing)、無ければ索引のどこに足すか (hint) と、足すときに節へ持たせるハッシュ
	struct Slot {
		Json* existing;
		Index::iterator hint;
		std::size_t hash;
	};

	JsonObjectBuilder();
	//索引の比較がメンバーの置き場を指すので、写しも移動もしない
	JsonObjectBuilder(const JsonObjectBuilder&) = delete;
	JsonObjectBuilder& operator=(const JsonObjectBuilder&) = delete;

	Slot locate(std::string_view key);
	//locate が existing を返さなかったキーだけを、その Slot で足す。locate との間に別のキーを足さないこと
	//  (reserve は構わない。索引はメンバーの位置を持つので、置き場が動いても挿入位置は変わらない)
	void append_at(const Slot& slot, std::string key, Json value);
	void set(std::string key, Json value);		//あれば値を置き換え、無ければ末尾に足す

	//メンバーの置き場。予算を数える呼び出し側が、伸ばす前に計上してから reserve する
	std::size_t size() const noexcept { return members_.size(); }
	std::size_t capacity() const noexcept { return members_.capacity(); }
	void reserve(std::size_t capacity) { members_.reserve(capacity); }

	Json take();	//組み立てたオブジェクト。以後この組み立ては使わない

private:
	Json::Object members_;
	Index index_;
};

}
