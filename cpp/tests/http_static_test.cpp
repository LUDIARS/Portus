// Domain: http-server
#include "test.hpp"
#include "portus/http_static.hpp"
#include "portus/id.hpp"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#endif

using portus::Reply;
using portus::RequestContext;
using portus::StaticFile;
using portus::StaticFilesOptions;
namespace fs = std::filesystem;

namespace {

class StaticFixture {
public:
	StaticFixture() : root(fs::temp_directory_path() / ("portus-static-" + portus::uuidv4())) {
		if (!fs::create_directory(root)) throw std::runtime_error("temporary directory already exists");
		write("index.html", "<!doctype html><title>Aedilis</title>");
		write("app.js", "0123456789");
		write("app.js.map", "{}");
		write("style.css", "body{}");
		write("favicon.svg", "<svg/>");
		write("favicon.ico", "ico");
		write("apple-touch-icon.png", "png");
		write("manifest.webmanifest", "{}");
		write("meetings.html", "<!doctype html><title>meetings</title>");
		write("empty.txt", "");
		write("notes.md", "# notes");
		write("big.txt", std::string(kMaxBytes + 1, 'x'));
		fs::create_directory(root / "assets");
		write("assets/logo.png", "logo");
		fs::create_directory(root / "dir.js");
	}
	~StaticFixture() {
		std::error_code ignored;
		fs::remove_all(root, ignored);
	}
	StaticFixture(const StaticFixture&) = delete;
	StaticFixture& operator=(const StaticFixture&) = delete;

	void write(const std::string& relative, const std::string& bytes) const {
		std::ofstream stream;
		stream.exceptions(std::ios::failbit | std::ios::badbit);
		stream.open(root / relative, std::ios::binary | std::ios::trunc);
		stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		stream.close();
	}

	StaticFilesOptions options(std::vector<StaticFile> files) const {
		StaticFilesOptions o;
		o.root = root;
		o.files = std::move(files);
		o.max_file_bytes = kMaxBytes;
		return o;
	}

	static constexpr std::size_t kMaxBytes = 64;
	const fs::path root;
};

std::string header_of(const Reply& reply, const std::string& name) {
	for (const auto& kv : reply.headers) {
		if (kv.first == name) return kv.second;
	}
	return "";
}

bool has_header(const Reply& reply, const std::string& name) {
	for (const auto& kv : reply.headers) {
		if (kv.first == name) return true;
	}
	return false;
}

Reply call(const portus::Handler& handler, const std::string& method, const std::string& range = "", bool with_range = false) {
	RequestContext ctx;
	ctx.method = method;
	if (with_range) ctx.headers.add("Range", range);
	return handler(ctx);
}

Reply get_range(const portus::Handler& handler, const std::string& range) {
	return call(handler, "GET", range, true);
}

//最終更新を 2015-10-21T07:28:00Z (UNIX 1445412480 秒、ミリ秒未満の端数なし) に置く。
//  Windows は FILETIME を OS の暦変換 (SystemTimeToFileTime) で作るので、実装の換算 (1601 年起点の定数) と独立に確かめられる
bool set_sample_write_time(const fs::path& path) {
#ifdef _WIN32
	SYSTEMTIME utc{};
	utc.wYear = 2015;
	utc.wMonth = 10;
	utc.wDay = 21;
	utc.wHour = 7;
	utc.wMinute = 28;
	FILETIME written;
	if (!SystemTimeToFileTime(&utc, &written)) return false;
	const HANDLE file = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) return false;
	const BOOL ok = SetFileTime(file, nullptr, nullptr, &written);
	CloseHandle(file);
	return ok != FALSE;
#else
	struct timespec times[2];
	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_OMIT;	//最終アクセスは変えない
	times[1].tv_sec = static_cast<time_t>(1445412480);
	times[1].tv_nsec = 0;
	return utimensat(AT_FDCWD, path.c_str(), times, 0) == 0;
#endif
}

//Windows で開発者モードが無いなどでリンクを作れない環境では、リンクの検査を飛ばす
bool try_symlink(const fs::path& target, const fs::path& link, bool directory) {
	std::error_code ec;
	if (directory) fs::create_directory_symlink(target, link, ec);
	else fs::create_symlink(target, link, ec);
	return !ec;
}

}

TEST(static_content_types, "static: Content-Type matches the @hono/node-server table for Aedilis extensions") {
	CHECK_EQ(portus::static_content_type("index.html").value_or(""), "text/html; charset=utf-8");
	CHECK_EQ(portus::static_content_type("app.js").value_or(""), "text/javascript; charset=utf-8");
	CHECK_EQ(portus::static_content_type("style.css").value_or(""), "text/css; charset=utf-8");
	CHECK_EQ(portus::static_content_type("app.js.map").value_or(""), "application/json");
	CHECK_EQ(portus::static_content_type("favicon.svg").value_or(""), "image/svg+xml; charset=utf-8");
	CHECK_EQ(portus::static_content_type("favicon.ico").value_or(""), "image/x-icon");
	CHECK_EQ(portus::static_content_type("apple-touch-icon.png").value_or(""), "image/png");
	CHECK_EQ(portus::static_content_type("manifest.webmanifest").value_or(""), "application/manifest+json");
	CHECK_EQ(portus::static_content_type("data.json").value_or(""), "application/json");
	CHECK_EQ(portus::static_content_type("robots.txt").value_or(""), "text/plain; charset=utf-8");
	CHECK_EQ(portus::static_content_type("UPPER.HTML").value_or(""), "text/html; charset=utf-8");
	CHECK(!portus::static_content_type("noext").has_value());
	CHECK(!portus::static_content_type("trailing.").has_value());
	CHECK(!portus::static_content_type("notes.md").has_value());
	CHECK(!portus::static_content_type("a.b-c").has_value());
	CHECK(!portus::static_content_type("dir.d/file").has_value());
}

TEST(static_routes_table, "static: routes are explicit GET and HEAD rows, '/' only with index_at_root") {
	const StaticFixture fx;
	StaticFilesOptions o = fx.options({ { "index.html", {} }, { "app.js", {} }, { "assets/logo.png", {} } });
	o.index_at_root = true;
	o.meta = portus::Json::object({ { "public", portus::Json(true) } });
	const std::vector<portus::RouteDef> routes = portus::static_file_routes(o);
	CHECK_EQ(routes.size(), 8U);
	const portus::Router router(routes);
	for (const char* method : { "GET", "HEAD" }) {
		CHECK(router.match(method, "/").has_value());
		CHECK(router.match(method, "/index.html").has_value());
		CHECK(router.match(method, "/app.js").has_value());
		CHECK(router.match(method, "/assets/logo.png").has_value());
	}
	//ルータは区切りごとに復号してから比べる
	CHECK(router.match("GET", "/app%2Ejs").has_value());
	CHECK(router.match("GET", "/app.js?v=1").has_value());
	CHECK(!router.match("GET", "/APP.JS").has_value());
	CHECK(!router.match("GET", "/missing.js").has_value());
	CHECK(!router.match("GET", "/assets").has_value());
	CHECK(!router.match("GET", "/app.js.map").has_value());
	CHECK(!router.match("POST", "/app.js").has_value());
	CHECK(router.match("GET", "/app.js")->def->meta.at("public").as_bool());

	o.index_at_root = false;
	const portus::Router without_index(portus::static_file_routes(o));
	CHECK(!without_index.match("GET", "/").has_value());
}

TEST(static_get_and_head, "static: GET returns the file with type, Last-Modified and extra headers; HEAD ignores Range") {
	const StaticFixture fx;
	CHECK(set_sample_write_time(fx.root / "app.js"));
	const portus::Handler handler = portus::static_file_handler(fx.options({}), { "app.js", { { "Cache-Control", "no-store" } } });
	const Reply get = call(handler, "GET");
	CHECK_EQ(get.status, 200);
	CHECK_EQ(get.body, "0123456789");
	CHECK_EQ(header_of(get, "content-type"), "text/javascript; charset=utf-8");
	CHECK_EQ(header_of(get, "cache-control"), "no-store");
	CHECK(!has_header(get, "accept-ranges"));
	//mtime の換算 (Windows は FILETIME、POSIX は file_clock) を既知の時刻で確かめる
	CHECK_EQ(header_of(get, "last-modified"), "Wed, 21 Oct 2015 07:28:00 GMT");

	//HEAD は全体の長さが要るので本文を持つ (サーバが送らない)。Range は見ない
	const Reply head = call(handler, "HEAD", "bytes=0-1", true);
	CHECK_EQ(head.status, 200);
	CHECK_EQ(head.body.size(), 10U);
	CHECK(!has_header(head, "content-range"));
	CHECK_EQ(header_of(head, "content-type"), "text/javascript; charset=utf-8");
	CHECK_EQ(header_of(head, "last-modified"), "Wed, 21 Oct 2015 07:28:00 GMT");
	CHECK_EQ(header_of(head, "cache-control"), "no-store");

	const Reply empty_range = get_range(handler, "");
	CHECK_EQ(empty_range.status, 200);
	CHECK_EQ(empty_range.body, "0123456789");
}

TEST(static_single_range, "static: Range follows @hono/node-server (single range 206, otherwise 416 or the whole file)") {
	const StaticFixture fx;
	const portus::Handler handler = portus::static_file_handler(fx.options({}), { "app.js", {} });
	struct Case {
		const char* range;
		int status;
		const char* body;
		const char* content_range;
	};
	const Case cases[] = {
		{ "bytes=0-4", 206, "01234", "bytes 0-4/10" },
		{ "bytes=5-", 206, "56789", "bytes 5-9/10" },
		{ "bytes=-3", 206, "789", "bytes 7-9/10" },
		{ "bytes=-100", 206, "0123456789", "bytes 0-9/10" },
		{ "bytes=2-1000", 206, "23456789", "bytes 2-9/10" },
		{ "bytes=007-008", 206, "78", "bytes 7-8/10" },
		{ "5-6", 206, "56", "bytes 5-6/10" },
		//合わない形は "0-" として全体を 206 で返す
		{ "bytes=0-1,3-4", 206, "0123456789", "bytes 0-9/10" },
		{ "items=0-1", 206, "0123456789", "bytes 0-9/10" },
		{ "bytes=-", 206, "0123456789", "bytes 0-9/10" },
		{ "bytes= 0-1", 206, "0123456789", "bytes 0-9/10" },
		{ "bytes=-0", 416, "", "bytes */10" },
		{ "bytes=10-", 416, "", "bytes */10" },
		{ "bytes=3-1", 416, "", "bytes */10" },
		{ "bytes=99999999999999999999999-", 416, "", "bytes */10" },
	};
	for (const Case& c : cases) {
		const Reply reply = get_range(handler, c.range);
		CHECK_EQ(reply.status, c.status);
		CHECK_EQ(reply.body, c.body);
		CHECK_EQ(header_of(reply, "content-range"), c.content_range);
		CHECK_EQ(header_of(reply, "accept-ranges"), "bytes");
		CHECK_EQ(header_of(reply, "content-type"), "text/javascript; charset=utf-8");
	}

	//同じ名前の Range が 2 つあれば ", " でつながり、合わない形になる
	RequestContext twice;
	twice.method = "GET";
	twice.headers.add("range", "bytes=0-1");
	twice.headers.add("range", "bytes=2-3");
	const Reply joined = handler(twice);
	CHECK_EQ(joined.status, 206);
	CHECK_EQ(joined.body, "0123456789");

	const portus::Handler empty = portus::static_file_handler(fx.options({}), { "empty.txt", {} });
	CHECK_EQ(call(empty, "GET").status, 200);
	CHECK_EQ(call(empty, "GET").body, "");
	const Reply empty_range = get_range(empty, "bytes=0-");
	CHECK_EQ(empty_range.status, 416);
	CHECK_EQ(header_of(empty_range, "content-range"), "bytes */0");
}

TEST(static_startup_rejects, "static: unsafe paths, links, directories, large files and bad options are rejected at startup") {
	const StaticFixture fx;
	const auto rejects = [&](const std::string& path) {
		CHECK_THROWS(portus::static_file_routes(fx.options({ { path, {} } })));
	};
	rejects("");
	rejects("../secret.txt");
	rejects("/app.js");
	rejects("assets//logo.png");
	rejects("assets\\logo.png");
	rejects(std::string("app\0.js", 7));
	rejects("./app.js");
	rejects("assets/../app.js");
	rejects(".hidden.txt");
	rejects("app.js.");
	rejects("C:app.js");
	rejects("app.js/");
	rejects("missing.js");
	rejects("dir.js");
	rejects("big.txt");
	rejects("notes.md");

	CHECK_THROWS(portus::static_file_routes(fx.options({ { "app.js", {} }, { "app.js", {} } })));
	StaticFilesOptions no_index = fx.options({ { "app.js", {} } });
	no_index.index_at_root = true;
	CHECK_THROWS(portus::static_file_routes(no_index));
	CHECK_THROWS(portus::static_file_routes(fx.options({ { "app.js", { { "Content-Type", "text/plain" } } } })));
	CHECK_THROWS(portus::static_file_routes(fx.options({ { "app.js", { { "Content-Length", "1" } } } })));
	CHECK_THROWS(portus::static_file_routes(fx.options({ { "app.js", { { "x-bad", "a\r\nb" } } } })));
	CHECK_THROWS(portus::static_file_routes(fx.options({ { "app.js", { { "bad name", "v" } } } })));
	StaticFilesOptions zero = fx.options({ { "app.js", {} } });
	zero.max_file_bytes = 0;
	CHECK_THROWS(portus::static_file_routes(zero));
	//max_file_bytes に既定は無い (指定しないと起動時に失敗する)
	StaticFilesOptions unset;
	unset.root = fx.root;
	unset.files = { { "app.js", {} } };
	CHECK_EQ(unset.max_file_bytes, 0U);
	CHECK_THROWS(portus::static_file_routes(unset));
	CHECK_THROWS(portus::static_file_handler(unset, { "app.js", {} }));
	StaticFilesOptions missing_root = fx.options({ { "app.js", {} } });
	missing_root.root = fx.root / "nope";
	CHECK_THROWS(portus::static_file_routes(missing_root));
	StaticFilesOptions file_root = fx.options({ { "app.js", {} } });
	file_root.root = fx.root / "app.js";
	CHECK_THROWS(portus::static_file_routes(file_root));

	CHECK_EQ(portus::static_file_routes(fx.options({ { "app.js", {} }, { "assets/logo.png", {} } })).size(), 4U);
}

TEST(static_startup_rejects_links, "static: symbolic links to files and directories are rejected") {
	const StaticFixture fx;
	if (try_symlink(fx.root / "app.js", fx.root / "link.js", false)) {
		CHECK_THROWS(portus::static_file_routes(fx.options({ { "link.js", {} } })));
	}
	if (try_symlink(fx.root / "assets", fx.root / "linked", true)) {
		CHECK_THROWS(portus::static_file_routes(fx.options({ { "linked/logo.png", {} } })));
	}
}

TEST(static_request_rechecks, "static: files removed, grown past the limit or replaced after startup are 404") {
	const StaticFixture fx;
	const StaticFile app{ "app.js", { { "Cache-Control", "no-store" } } };
	const portus::Handler app_handler = portus::static_file_handler(fx.options({}), app);
	const portus::Handler css_handler = portus::static_file_handler(fx.options({}), { "style.css", {} });
	const portus::Handler logo_handler = portus::static_file_handler(fx.options({}), { "assets/logo.png", {} });

	//起動後の変更は次の要求から見える (要求ごとに読む)
	fx.write("app.js", "changed");
	CHECK_EQ(call(app_handler, "GET").body, "changed");

	fs::remove(fx.root / "app.js");
	const Reply gone = call(app_handler, "GET");
	CHECK_EQ(gone.status, 404);
	CHECK_EQ(header_of(gone, "cache-control"), "no-store");
	CHECK_EQ(call(app_handler, "HEAD").status, 404);

	fx.write("style.css", std::string(StaticFixture::kMaxBytes + 1, 'c'));
	CHECK_EQ(call(css_handler, "GET").status, 404);
	fx.write("style.css", std::string(StaticFixture::kMaxBytes, 'c'));
	CHECK_EQ(call(css_handler, "GET").status, 200);

	fs::remove(fx.root / "assets" / "logo.png");
	fs::create_directory(fx.root / "assets" / "logo.png");
	CHECK_EQ(call(logo_handler, "GET").status, 404);

	if (try_symlink(fx.root / "index.html", fx.root / "app.js", false)) {
		CHECK_EQ(call(app_handler, "GET").status, 404);
	}
}

TEST(static_custom_route, "static: a handler can back a route with path variables (meetings.html behind /meeting/{id})") {
	const StaticFixture fx;
	const portus::Handler meetings = portus::static_file_handler(fx.options({}), { "meetings.html", { { "X-Frame-Options", "DENY" } } });
	const portus::Router router({ portus::RouteDef("GET", "/meeting/{id}", meetings) });
	const auto match = router.match("GET", "/meeting/0b6e2c4e-5a3c-4c7e-9a43-2f3d1c0b9a10");
	CHECK(match.has_value());
	RequestContext ctx;
	ctx.method = "GET";
	const Reply reply = match->def->handler(ctx);
	CHECK_EQ(reply.status, 200);
	CHECK_EQ(reply.body, "<!doctype html><title>meetings</title>");
	CHECK_EQ(header_of(reply, "content-type"), "text/html; charset=utf-8");
	CHECK_EQ(header_of(reply, "x-frame-options"), "DENY");
}
