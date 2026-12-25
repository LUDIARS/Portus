// Domain: web-source
#pragma once
//XML の要素 1 つ
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace portus::web::xml {

class Node {
public:
	Node();
	~Node();
	Node(Node&&) noexcept;
	Node& operator=(Node&&) noexcept;

	//文だけの要素ではない (属性・子の要素・CDATA のどれかがある)
	[[nodiscard]] bool has_parts() const { return parts_ != nullptr; }
	//CDATA が 1 つだけあればその中身、無ければ (いくつもあるときも) その外の文。前後の空白は除いてある
	[[nodiscard]] const std::string& text() const;

	//その名前の子の要素 (名前空間は除いた名前)
	[[nodiscard]] const std::vector<Node>& all(std::string_view name) const;
	//その名前の子がちょうど 1 つあるときだけ、それ
	[[nodiscard]] const Node* only(std::string_view name) const;
	//無ければ null
	[[nodiscard]] const std::string* attribute(std::string_view name) const;

	void append_text(std::string_view text) { text_ += text; }
	void add_cdata(std::string text);
	void add_child(const std::string& name, Node child);
	void set_attribute(const std::string& name, std::string value);

private:
	struct Parts;
	Parts& parts();

	std::string text_;
	std::unique_ptr<Parts> parts_;		//ほとんどの要素は文だけなので、分けて持つ
};

}
