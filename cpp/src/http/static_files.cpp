// Domain: http-server
//静的配信のハンドラとルートを作る。起動時に検査して返す集合を固定し、要求ごとには同じ検査をしてから上限付きで読む
#include "portus/http_static.hpp"

#include <memory>
#include <set>
#include <stdexcept>
#include <utility>

#include "http_date.hpp"
#include "portus/util.hpp"
#include "static_file_access.hpp"
#include "static_path.hpp"
#include "static_range.hpp"

namespace portus {

namespace {

//ハンドラが組み立てる、またはサーバが付けるヘッダ。追加ヘッダで二重にしない
constexpr std::string_view kReservedHeaders[] = {
	"content-type", "last-modified", "content-range", "accept-ranges",
	"content-length", "connection", "transfer-encoding", "x-request-id",
};

//起動時に固めた 1 ファイルぶんの情報。ハンドラが共有して読むだけ
struct StaticEntry {
	std::filesystem::path root;
	std::vector<std::string> segments;
	std::string relative;
	std::string content_type;
	std::size_t max_bytes = 0;
	HeaderList extra_headers;
};

[[noreturn]] void reject(const std::string& relative, const std::string& why) {
	throw std::invalid_argument("static file \"" + relative + "\": " + why);
}

void check_extra_headers(const StaticFile& file) {
	for (const auto& kv : file.headers) {
		const std::string name = to_lower(kv.first);
		if (!is_valid_header_name(name) || !is_valid_header_value(kv.second)) reject(file.path, "invalid header " + name);
		for (const std::string_view reserved : kReservedHeaders) {
			if (name == reserved) reject(file.path, "header " + name + " is set by the server");
		}
	}
}

std::shared_ptr<const StaticEntry> make_entry(const StaticFilesOptions& options, const StaticFile& file, const std::filesystem::path& root) {
	if (options.max_file_bytes == 0) throw std::invalid_argument("static max_file_bytes must be set to a positive size");
	std::optional<std::vector<std::string>> segments = detail::split_static_path(file.path);
	if (!segments) reject(file.path, "path must be relative and use only [A-Za-z0-9._-] segments");
	std::optional<std::string> content_type = static_content_type(file.path);
	if (!content_type) reject(file.path, "extension has no content type");
	check_extra_headers(file);
	std::uintmax_t size = 0;
	const detail::StaticFileProblem problem = detail::inspect_static_file(root, *segments, options.max_file_bytes, size);
	if (problem != detail::StaticFileProblem::none) reject(file.path, detail::describe_static_problem(problem));

	auto entry = std::make_shared<StaticEntry>();
	entry->root = root;
	entry->segments = std::move(*segments);
	entry->relative = file.path;
	entry->content_type = std::move(*content_type);
	entry->max_bytes = options.max_file_bytes;
	for (const auto& kv : file.headers) entry->extra_headers.emplace_back(to_lower(kv.first), kv.second);
	return entry;
}

//同じ名前のヘッダが複数あれば ", " でつなぐ (Fetch の Headers.get と同じ)
std::string joined_header(const Headers& headers, std::string_view name) {
	std::string out;
	bool first = true;
	for (const auto& kv : headers.all()) {
		if (kv.first != name) continue;
		if (!first) out += ", ";
		out += kv.second;
		first = false;
	}
	return out;
}

Reply with_extra(Reply reply, const StaticEntry& entry) {
	for (const auto& kv : entry.extra_headers) reply.headers.push_back(kv);
	return reply;
}

Reply serve(const StaticEntry& entry, RequestContext& ctx) {
	std::optional<detail::StaticFileContent> content = detail::read_static_file(entry.root, entry.segments, entry.max_bytes);
	if (!content) {
		ctx.log.warn("static file unavailable", Json::object({ { "file", Json(entry.relative) } }));
		return with_extra(text("not found.", 404), entry);
	}
	const std::size_t size = content->bytes.size();
	HeaderList headers = { { "content-type", entry.content_type }, { "last-modified", detail::http_date(content->modified_ms) } };
	//HEAD は Range を見ずに全体の長さを返す (Portus は本文の長さで content-length を付け、HEAD では本文を送らない)
	if (ctx.method == "HEAD") return with_extra(Reply(200, std::move(content->bytes), std::move(headers)), entry);

	const std::string range = joined_header(ctx.headers, "range");
	if (range.empty()) return with_extra(Reply(200, std::move(content->bytes), std::move(headers)), entry);

	headers.emplace_back("accept-ranges", "bytes");
	const std::optional<detail::ByteRange> resolved = detail::resolve_byte_range(range, size);
	//満たせない範囲 (416) は全体の長さだけを示す
	headers.emplace_back("content-range", resolved
		? "bytes " + std::to_string(resolved->first) + "-" + std::to_string(resolved->last) + "/" + std::to_string(size)
		: "bytes */" + std::to_string(size));
	if (!resolved) return with_extra(Reply(416, "", std::move(headers)), entry);
	std::string part = content->bytes.substr(resolved->first, resolved->last - resolved->first + 1);
	return with_extra(Reply(206, std::move(part), std::move(headers)), entry);
}

Handler make_handler(std::shared_ptr<const StaticEntry> entry) {
	return [entry = std::move(entry)](RequestContext& ctx) -> Reply { return serve(*entry, ctx); };
}

void add_routes(std::vector<RouteDef>& routes, const std::string& url_path, const Handler& handler, const StaticFilesOptions& options,
	const std::string& relative) {
	routes.emplace_back("GET", url_path, handler, options.meta, "static " + relative);
	routes.emplace_back("HEAD", url_path, handler, options.meta, "static " + relative);
}

}

Handler static_file_handler(const StaticFilesOptions& options, const StaticFile& file) {
	return make_handler(make_entry(options, file, detail::canonical_static_root(options.root)));
}

std::vector<RouteDef> static_file_routes(const StaticFilesOptions& options) {
	const std::filesystem::path root = detail::canonical_static_root(options.root);
	std::vector<RouteDef> routes;
	std::set<std::string> seen;
	bool index_found = false;
	for (const StaticFile& file : options.files) {
		if (!seen.insert(file.path).second) reject(file.path, "listed twice");
		const Handler handler = make_handler(make_entry(options, file, root));
		if (options.index_at_root && file.path == options.index_file) {
			add_routes(routes, "/", handler, options, file.path);
			index_found = true;
		}
		add_routes(routes, "/" + file.path, handler, options, file.path);
	}
	if (options.index_at_root && !index_found) reject(options.index_file, "index_file is not listed in files");
	return routes;
}

}
