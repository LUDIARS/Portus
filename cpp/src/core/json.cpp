// Domain: foundation-runtime
#include "portus/json.hpp"

//値の組み立てと読み出し。出力は json_write.cpp、解析は json_parse.cpp
namespace portus {

Json Json::object(std::initializer_list<Member> members) {
	Json j;
	j.v_ = Object(members);
	return j;
}

Json Json::array(std::initializer_list<Json> items) {
	Json j;
	j.v_ = Array(items);
	return j;
}

Json Json::from_members(Object members) {
	Json j;
	j.v_ = std::move(members);
	return j;
}

bool Json::as_bool(bool fallback) const {
	const bool* p = std::get_if<bool>(&v_);
	return p ? *p : fallback;
}

double Json::as_number(double fallback) const {
	const double* p = std::get_if<double>(&v_);
	return p ? *p : fallback;
}

const std::string& Json::as_string() const {
	static const std::string empty;
	const std::string* p = std::get_if<std::string>(&v_);
	return p ? *p : empty;
}

const Json::Array& Json::items() const {
	static const Array empty;
	const Array* p = std::get_if<Array>(&v_);
	return p ? *p : empty;
}

const Json::Object& Json::members() const {
	static const Object empty;
	const Object* p = std::get_if<Object>(&v_);
	return p ? *p : empty;
}

const Json* Json::find(std::string_view key) const {
	for (const Member& m : members()) {
		if (m.first == key) return &m.second;
	}
	return nullptr;
}

const Json& Json::at(std::string_view key) const {
	static const Json null;
	const Json* p = find(key);
	return p ? *p : null;
}

void Json::set(std::string key, Json value) {
	if (!is_object()) v_ = Object();
	Object& obj = std::get<Object>(v_);
	for (Member& m : obj) {
		if (m.first == key) {
			m.second = std::move(value);
			return;
		}
	}
	obj.emplace_back(std::move(key), std::move(value));
}

void Json::push_back(Json value) {
	if (!is_array()) v_ = Array();
	std::get<Array>(v_).push_back(std::move(value));
}

}
