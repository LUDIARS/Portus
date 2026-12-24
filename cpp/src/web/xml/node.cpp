// Domain: web-source
#include "portus/web/xml/node.hpp"

#include <functional>
#include <map>
#include <utility>

namespace portus::web::xml {

struct Node::Parts {
	std::map<std::string, std::vector<Node>, std::less<>> children;
	std::map<std::string, std::string, std::less<>> attributes;
	std::vector<std::string> cdata;
};

Node::Node() = default;
Node::~Node() = default;
Node::Node(Node&&) noexcept = default;
Node& Node::operator=(Node&&) noexcept = default;

const std::string& Node::text() const {
	return parts_ && parts_->cdata.size() == 1 ? parts_->cdata.front() : text_;
}

const std::vector<Node>& Node::all(std::string_view name) const {
	static const std::vector<Node> none;
	if (!parts_) return none;
	const auto found = parts_->children.find(name);
	return found == parts_->children.end() ? none : found->second;
}

const Node* Node::only(std::string_view name) const {
	const std::vector<Node>& nodes = all(name);
	return nodes.size() == 1 ? &nodes.front() : nullptr;
}

const std::string* Node::attribute(std::string_view name) const {
	if (!parts_) return nullptr;
	const auto found = parts_->attributes.find(name);
	return found == parts_->attributes.end() ? nullptr : &found->second;
}

void Node::add_cdata(std::string text) {
	parts().cdata.push_back(std::move(text));
}

void Node::set_attribute(const std::string& name, std::string value) {
	parts().attributes.insert_or_assign(name, std::move(value));
}

void Node::add_child(const std::string& name, Node child) {
	parts().children[name].push_back(std::move(child));
}

Node::Parts& Node::parts() {
	if (!parts_) parts_ = std::make_unique<Parts>();
	return *parts_;
}

}
