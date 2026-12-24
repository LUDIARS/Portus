// Domain: http-server
#include "portus/http.hpp"

#include <cstdlib>
#include <stdexcept>

#include <lorica/checked_size.hpp>

#include "portus/util.hpp"

namespace portus {

static bool is_word(std::string_view s) {
	if (s.empty()) return false;
	for (const char c : s) {
		const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
		if (!ok) return false;
	}
	return true;
}

//"モジュール#関数" は [A-Za-z0-9_] だけ
static void check_handler_ref(const std::string& ref) {
	const std::size_t hash = ref.find('#');
	if (hash == std::string::npos || !is_word(std::string_view(ref).substr(0, hash)) || !is_word(std::string_view(ref).substr(hash + 1))) {
		throw std::invalid_argument("invalid handler \"" + ref + "\" (expected \"module#function\")");
	}
}

RouteDef::RouteDef(std::string method_, std::string path_, Handler handler_, Json meta_, std::string note_)
	: method(std::move(method_)), path(std::move(path_)), handler(std::move(handler_)), meta(std::move(meta_)), note(std::move(note_)) {}

RouteDef::RouteDef(std::string method_, std::string path_, const char* handler_ref_, Json meta_, std::string note_)
	: method(std::move(method_)), path(std::move(path_)), handler_ref(handler_ref_), meta(std::move(meta_)), note(std::move(note_)) {}

RouteDef::RouteDef(std::string method_, std::string path_, std::string handler_ref_, Json meta_, std::string note_)
	: method(std::move(method_)), path(std::move(path_)), handler_ref(std::move(handler_ref_)), meta(std::move(meta_)), note(std::move(note_)) {}

RouteDef& RouteDef::with_body_limit(std::size_t bytes, HeadReplyBuilder too_large) {
	max_body_bytes = bytes;
	body_too_large = std::move(too_large);
	return *this;
}

RouteDef& RouteDef::without_body_merge() {
	should_merge_body = false;
	return *this;
}

//既定: 空の区切りを捨てる。strict: 先頭の / を 1 つ外し、残りを空の区切りも含めて / で区切る ("/" は空の区切り 1 つ)
static std::vector<std::string> split_path(std::string_view path, bool strict) {
	if (strict) {
		if (!path.empty() && path.front() == '/') path.remove_prefix(1);
		return split(path, '/');
	}
	std::vector<std::string> out;
	for (std::string& part : split(path, '/')) {
		if (!part.empty()) out.push_back(std::move(part));
	}
	return out;
}

//-?[0-9]+(\.[0-9]+)?
static bool is_number_value(std::string_view v) {
	std::size_t i = 0;
	if (i < v.size() && v[i] == '-') ++i;
	const std::size_t int_start = i;
	while (i < v.size() && v[i] >= '0' && v[i] <= '9') ++i;
	if (i == int_start) return false;
	if (i == v.size()) return true;
	if (v[i] != '.') return false;
	const std::size_t frac_start = ++i;
	while (i < v.size() && v[i] >= '0' && v[i] <= '9') ++i;
	return i > frac_start && i == v.size();
}

static bool method_matches(const RouterOptions& options, const std::string& route_method, std::string_view method) {
	return route_method == method || (options.head_uses_get && method == "HEAD" && route_method == "GET");
}

//{name}, {name:string}, {name:number}, {name:*} を変数の区切りにする。それ以外の {..} はリテラルのまま
static void parse_segment(const std::string& seg, bool& is_param, bool& is_number, bool& is_rest, std::string& text) {
	text = seg;
	if (seg.size() < 3 || seg.front() != '{' || seg.back() != '}') return;
	std::string name = seg.substr(1, seg.size() - 2);
	std::string type;
	const std::size_t colon = name.find(':');
	if (colon != std::string::npos) {
		type = name.substr(colon + 1);
		name = name.substr(0, colon);
		if (type != "string" && type != "number" && type != "*") return;
	}
	if (!is_word(name) || (name[0] >= '0' && name[0] <= '9')) return;
	is_param = true;
	is_number = type == "number";
	is_rest = type == "*";
	text = name;
}

Router::Router(std::vector<RouteDef> defs, RouterOptions options) : options_(options) {
	for (RouteDef& def : defs) {
		if (def.method.empty()) throw std::invalid_argument("route method is empty");
		for (const char c : def.method) {
			if (c < 'A' || c > 'Z') throw std::invalid_argument("invalid method \"" + def.method + "\"");
		}
		if (!def.handler) check_handler_ref(def.handler_ref);
		if (options_.strict_paths && (def.path.empty() || def.path.front() != '/')) {
			throw std::invalid_argument("route path \"" + def.path + "\" must start with \"/\"");
		}

		Compiled route;
		const std::vector<std::string> segments = split_path(def.path, options_.strict_paths);
		for (std::size_t i = 0; i < segments.size(); ++i) {
			Segment s;
			parse_segment(segments[i], s.is_param, s.is_number, s.is_rest, s.text);
			//残り全部を受ける変数は最後だけ。途中に置くと、どこまでを受けるかが表から読めなくなる
			if (s.is_rest && i + 1 != segments.size()) {
				throw std::invalid_argument("route path \"" + def.path + "\": {" + s.text + ":*} must be the last segment");
			}
			route.segments.push_back(std::move(s));
		}
		route.def = std::make_shared<const RouteDef>(std::move(def));
		routes_.push_back(std::move(route));
	}
}

//区切ってから区切りごとに復号する (%2F を区切りとして扱わない)。復号できない区切りも捨てずに印を付けて残す
std::vector<Router::PathPart> Router::split_target(std::string_view url) const {
	std::vector<std::string> raw = split_path(url.substr(0, url.find('?')), options_.strict_paths);
	std::vector<PathPart> parts(raw.size());
	for (std::size_t i = 0; i < raw.size(); ++i) {
		parts[i].decodable = percent_decode_strict(raw[i], parts[i].decoded);
		parts[i].raw = std::move(raw[i]);
	}
	return parts;
}

bool Router::match_segments(const Compiled& route, const std::vector<PathPart>& parts, Json& params) {
	const bool has_rest = !route.segments.empty() && route.segments.back().is_rest;
	const std::size_t fixed = has_rest ? route.segments.size() - 1 : route.segments.size();
	if (has_rest ? parts.size() < fixed : parts.size() != fixed) return false;

	for (std::size_t i = 0; i < fixed; ++i) {
		const Segment& seg = route.segments[i];
		if (!parts[i].decodable) return false;	//不正な % 列・UTF-8 の区切りは固定の区切りにも変数にも一致させない
		const std::string& value = parts[i].decoded;
		if (!seg.is_param) {
			if (seg.text != value) return false;
		} else if (value.empty()) {
			return false;	//strict のときだけ起きる。変数は空の区切りに一致させない (/m/{id} は /m/ に一致しない)
		} else if (!seg.is_number) {
			params.set(seg.text, Json(value));
		} else if (is_number_value(value)) {
			params.set(seg.text, Json(std::strtod(value.c_str(), nullptr)));
		} else {
			return false;
		}
	}
	if (!has_rest) return true;

	//残りは復号せず、受け取ったままの区切りを / で繋ぐ (Hono の末尾 * と同じく %2F や不正な % 列を含んでも一致させる)
	//  復号した値を繋ぐと %2F と / を区別できない。区切りが要る呼び出し側は値を / で分けてから区切りごとに復号する
	std::size_t total = 0;
	for (std::size_t i = fixed; i < parts.size(); ++i) {
		const auto next = lorica::checked_add(total, parts[i].raw.size() + 1);
		if (!next) return false;
		total = *next;
	}
	std::string rest;
	rest.reserve(total);
	for (std::size_t i = fixed; i < parts.size(); ++i) {
		if (i > fixed) rest.push_back('/');
		rest += parts[i].raw;
	}
	params.set(route.segments.back().text, Json(std::move(rest)));
	return true;
}

std::optional<RouteMatch> Router::match(std::string_view method, std::string_view url) const {
	const std::vector<PathPart> parts = split_target(url);

	const std::size_t q = url.find('?');
	for (const Compiled& route : routes_) {
		if (!method_matches(options_, route.def->method, method)) continue;
		Json params = Json::object();
		if (!match_segments(route, parts, params)) continue;

		RouteMatch m;
		m.def = route.def;
		if (q != std::string_view::npos) m.raw_query = std::string(url.substr(q + 1));
		m.query = q == std::string_view::npos ? Json::object() : parse_query_string(m.raw_query);
		for (const Json::Member& p : params.members()) m.query.set(p.first, p.second);
		m.params = std::move(params);
		return m;
	}
	return std::nullopt;
}

bool Router::has_path(std::string_view url) const {
	const std::vector<PathPart> parts = split_target(url);
	for (const Compiled& route : routes_) {
		Json params = Json::object();
		if (match_segments(route, parts, params)) return true;
	}
	return false;
}

std::vector<RouteDef> Router::list() const {
	std::vector<RouteDef> out;
	for (const Compiled& route : routes_) out.push_back(*route.def);
	return out;
}

}
