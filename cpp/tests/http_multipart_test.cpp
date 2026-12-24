// Domain: http-server
#include "test.hpp"
#include "portus/http_multipart.hpp"

#include <string>

using portus::MultipartLimits;
using portus::MultipartResult;
using portus::MultipartStatus;

namespace {

//undici の FormData が付ける形の boundary
const std::string kBoundary = "----formdata-undici-012345678901";
const std::string kType = "multipart/form-data; boundary=" + kBoundary;

std::string field_part(const std::string& boundary, const std::string& name, const std::string& value) {
	return "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + value + "\r\n";
}

std::string raw_part(const std::string& boundary, const std::string& headers, const std::string& content) {
	return "--" + boundary + "\r\n" + headers + "\r\n" + content + "\r\n";
}

std::string closing(const std::string& boundary) {
	return "--" + boundary + "--\r\n";
}

lorica::budget_limits generous() {
	return lorica::budget_limits{ std::size_t{1} << 24, 1000, 10000, 0 };
}

MultipartResult parse(const std::string& type, const std::string& body, const MultipartLimits& limits = MultipartLimits()) {
	lorica::input_budget budget(generous());
	return portus::parse_multipart_form_data(type, body, limits, budget);
}

MultipartStatus status_of(const std::string& type, const std::string& body, const MultipartLimits& limits = MultipartLimits()) {
	return parse(type, body, limits).status;
}

//JPEG らしいバイト列。NUL・CRLF・区切りの一部 (完全な区切りではない) を含む
std::string sample_photo() {
	std::string photo = "\xFF\xD8\xFF\xE0";
	photo.push_back('\0');
	photo += "\r\n--x\r\n----formdata-undici\r\n--";
	photo += "\xFF\xD9";
	return photo;
}

}

TEST(multipart_gps_form, "multipart: GPS check-in form yields fields and a file range into the body") {
	const std::string photo = sample_photo();
	const std::string body = field_part(kBoundary, "locationStatement", "stmt.token")
		+ field_part(kBoundary, "lat", "35.681236")
		+ field_part(kBoundary, "lon", "139.767125")
		+ field_part(kBoundary, "accuracyM", "12")
		+ field_part(kBoundary, "positionAt", "1791190800000")
		+ raw_part(kBoundary, "Content-Disposition: form-data; name=\"photo\"; filename=\"photo.jpg\"\r\nContent-Type: image/jpeg\r\n", photo)
		+ closing(kBoundary);
	const MultipartResult r = parse(kType, body);
	CHECK(r.ok());
	CHECK_EQ(r.form.fields.size(), 5U);
	CHECK_EQ(r.form.fields.at("locationStatement"), "stmt.token");
	CHECK_EQ(r.form.fields.at("lat"), "35.681236");
	CHECK_EQ(r.form.fields.at("positionAt"), "1791190800000");
	CHECK_EQ(r.form.files.size(), 1U);
	const portus::MultipartFile& file = r.form.files.at("photo");
	CHECK_EQ(file.name, "photo");
	CHECK_EQ(file.filename, "photo.jpg");
	CHECK_EQ(file.content_type, "image/jpeg");
	CHECK_EQ(file.length, photo.size());
	CHECK_EQ(body.substr(file.offset, file.length), photo);
}

TEST(multipart_last_wins, "multipart: the same name is last-wins across fields and files (Hono parseBody)") {
	const std::string body = field_part(kBoundary, "a", "1")
		+ field_part(kBoundary, "a", "2")
		+ raw_part(kBoundary, "Content-Disposition: form-data; name=\"x\"; filename=\"x.bin\"\r\n", "file")
		+ field_part(kBoundary, "x", "text")
		+ field_part(kBoundary, "y", "text")
		+ raw_part(kBoundary, "Content-Disposition: form-data; name=\"y\"; filename=\"y.bin\"\r\n", "file")
		+ closing(kBoundary);
	const MultipartResult r = parse(kType, body);
	CHECK(r.ok());
	CHECK_EQ(r.form.fields.at("a"), "2");
	CHECK_EQ(r.form.fields.at("x"), "text");
	CHECK(r.form.files.count("x") == 0);
	CHECK(r.form.fields.count("y") == 0);
	CHECK_EQ(r.form.files.at("y").filename, "y.bin");
}

TEST(multipart_content_type_parsing, "multipart: boundary comes from a WHATWG-parsed Content-Type") {
	const std::string spaced = field_part("q b", "a", "1") + closing("q b");
	CHECK(status_of("Multipart/Form-Data; Charset=utf-8; BOUNDARY=\"q b\"", spaced) == MultipartStatus::ok);
	//引用符なしの値は末尾の空白だけを落とす ("q b   " → "q b")
	CHECK(status_of("  multipart/form-data ; boundary=q b   ", spaced) == MultipartStatus::ok);
	const std::string first = field_part("first", "a", "1") + closing("first");
	CHECK(status_of("multipart/form-data; boundary=first; boundary=second", first) == MultipartStatus::ok);
	const std::string escaped = field_part("ab", "a", "1") + closing("ab");
	CHECK(status_of("multipart/form-data; boundary=\"a\\b\"", escaped) == MultipartStatus::ok);
	CHECK(status_of("multipart/form-data; junk; boundary=ab", escaped) == MultipartStatus::ok);
}

TEST(multipart_not_multipart, "multipart: other media types are not_multipart") {
	const std::string body = field_part("ab", "a", "1") + closing("ab");
	CHECK(status_of("application/x-www-form-urlencoded", body) == MultipartStatus::not_multipart);
	CHECK(status_of("text/plain; boundary=ab", body) == MultipartStatus::not_multipart);
	CHECK(status_of("", body) == MultipartStatus::not_multipart);
	CHECK(status_of("multipart/mixed; boundary=ab", body) == MultipartStatus::not_multipart);
	CHECK(status_of("multipart; boundary=ab", body) == MultipartStatus::not_multipart);
	CHECK(status_of("multipart/form-data x; boundary=ab", body) == MultipartStatus::not_multipart);
}

TEST(multipart_invalid_boundary, "multipart: missing, empty, long or non-bchars boundaries are rejected") {
	const std::string body = closing("ab");
	CHECK(status_of("multipart/form-data", body) == MultipartStatus::invalid_boundary);
	CHECK(status_of("multipart/form-data; boundary=", body) == MultipartStatus::invalid_boundary);
	CHECK(status_of("multipart/form-data; boundary=\"\"", body) == MultipartStatus::invalid_boundary);
	CHECK(status_of("multipart/form-data; boundary=a@b", body) == MultipartStatus::invalid_boundary);
	CHECK(status_of("multipart/form-data; boundary=\"ab \"", body) == MultipartStatus::invalid_boundary);
	const std::string b70(70, 'b');
	CHECK(status_of("multipart/form-data; boundary=" + b70, closing(b70)) == MultipartStatus::ok);
	CHECK(status_of("multipart/form-data; boundary=" + b70 + "b", closing(b70 + "b")) == MultipartStatus::invalid_boundary);
}

TEST(multipart_framing, "multipart: only CRLFs may surround the delimiters (undici); preamble, epilogue and broken framing are malformed") {
	const std::string type = "multipart/form-data; boundary=b";
	//undici は本文の前後の CRLF だけを読み飛ばす
	const MultipartResult crlfs = parse(type, "\r\n\r\n" + field_part("b", "a", "1") + "--b--\r\n\r\n");
	CHECK(crlfs.ok());
	CHECK_EQ(crlfs.form.fields.at("a"), "1");
	CHECK(status_of(type, field_part("b", "a", "1") + "--b--") == MultipartStatus::ok);
	const MultipartResult empty_form = parse(type, "--b--");
	CHECK(empty_form.ok());
	CHECK(empty_form.form.fields.empty() && empty_form.form.files.empty());
	CHECK(status_of(type, "\r\n--b--\r\n") == MultipartStatus::ok);

	//前置き・後置きは undici と同じく失敗 (Node 版は parseBody が例外になり 400)
	CHECK(status_of(type, "preamble text\r\n" + field_part("b", "a", "1") + "--b--\r\n") == MultipartStatus::malformed);
	CHECK(status_of(type, " \r\n" + field_part("b", "a", "1") + "--b--") == MultipartStatus::malformed);
	CHECK(status_of(type, field_part("b", "a", "1") + "--b--\r\nepilogue") == MultipartStatus::malformed);
	CHECK(status_of(type, field_part("b", "a", "1") + "--b-- ") == MultipartStatus::malformed);
	CHECK(status_of(type, field_part("b", "a", "1") + "--b--\n") == MultipartStatus::malformed);
	CHECK(status_of(type, field_part("b", "a", "1") + "--b--\r\n--b\r\n") == MultipartStatus::malformed);

	CHECK(status_of(type, "") == MultipartStatus::malformed);
	CHECK(status_of(type, "\r\n") == MultipartStatus::malformed);
	CHECK(status_of(type, "no boundary here") == MultipartStatus::malformed);
	CHECK(status_of(type, "--b\r\nContent-Disposition: form-data; name=\"a\"\r\n\r\nvalue") == MultipartStatus::malformed);
	CHECK(status_of(type, "--bX\r\n") == MultipartStatus::malformed);
	CHECK(status_of(type, "--b\r\nContent-Disposition: form-data; name=\"a\"") == MultipartStatus::malformed);
	//区切りの後に "--" も CRLF も無い
	CHECK(status_of(type, field_part("b", "a", "1") + "--bb\r\n") == MultipartStatus::malformed);
	//失敗したときは途中まで読んだ欄も返さない
	const MultipartResult broken = parse(type, field_part("b", "a", "1") + "--b\r\nNoColon\r\n\r\nx\r\n--b--");
	CHECK(broken.status == MultipartStatus::malformed);
	CHECK(broken.form.fields.empty());
}

TEST(multipart_part_headers, "multipart: Content-Disposition must be exactly form-data; name=\"...\" (undici) and part headers are checked") {
	const std::string type = "multipart/form-data; boundary=b";
	auto one = [&](const std::string& headers) { return status_of(type, raw_part("b", headers, "v") + closing("b")); };
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\n") == MultipartStatus::ok);
	//ヘッダ名は大小を見ない。':' の後の空白は無くても多くてもよい。知らないヘッダは読み飛ばす
	CHECK(one("CONTENT-DISPOSITION:form-data; name=\"a\"\r\nX-Extra: 1\r\n") == MultipartStatus::ok);
	CHECK(one("Content-Disposition: \t form-data; name=\"a\"; filename=\"f.bin\"\r\n") == MultipartStatus::ok);
	//Content-Transfer-Encoding はちょうど "base64" だけを拒み、他の値は undici と同じく本文のまま
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\nContent-Transfer-Encoding: binary\r\n") == MultipartStatus::ok);
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\nContent-Transfer-Encoding: quoted-printable\r\n") == MultipartStatus::ok);
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\nContent-Transfer-Encoding: BASE64\r\n") == MultipartStatus::ok);
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\nContent-Transfer-Encoding: base64  \r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\nContent-Transfer-Encoding: base64\r\nContent-Transfer-Encoding: 8bit\r\n")
		== MultipartStatus::ok);

	CHECK(one("") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Type: text/plain\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: attachment; name=\"a\"\r\n") == MultipartStatus::malformed);
	//undici は `form-data; name="` をバイト列のまま比べる (大小・空白・引用符なしの値を受けない)
	CHECK(one("Content-Disposition: FORM-DATA; NAME=\"a\"\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data;name=\"a\"\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data;  name=\"a\"\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=a\r\n") == MultipartStatus::malformed);
	//name の後は `; filename="..."` だけ。他の属性・順の入れ替え・空白の違い・行末の空白は失敗
	CHECK(one("Content-Disposition: form-data; name=\"a\"; size=1\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"; filename=\"f\"; size=1\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; filename=\"f\"; name=\"a\"\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\";filename=\"f\"\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"; filename=f\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\" \r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name*=UTF-8''a\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"; filename*=UTF-8''x.jpg\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"x\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\nContent-Transfer-Encoding: base64\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"\r\nNoColon\r\n") == MultipartStatus::malformed);
	CHECK(one("Content-Disposition: form-data; name=\"a\"\nX: y\r\n") == MultipartStatus::malformed);
	CHECK(one("Bad Name: x\r\nContent-Disposition: form-data; name=\"a\"\r\n") == MultipartStatus::malformed);

	//Content-Disposition が 2 つあれば後のものが効く (filename の有無も含めて)
	const MultipartResult twice = parse(type, raw_part("b",
		"Content-Disposition: form-data; name=\"first\"; filename=\"f\"\r\nContent-Disposition: form-data; name=\"second\"\r\n", "v")
		+ closing("b"));
	CHECK(twice.ok());
	CHECK_EQ(twice.form.fields.at("second"), "v");
	CHECK(twice.form.files.empty());
}

TEST(multipart_names_and_types, "multipart: %0A %0D %22 in names are decoded and file types follow File.type") {
	const std::string type = "multipart/form-data; boundary=b";
	const std::string body = raw_part("b", "Content-Disposition: form-data; name=\"a%22b%0Ac%0d%41\"\r\n", "v")
		+ raw_part("b", "Content-Disposition: form-data; name=\"plain\"; filename=\"x%22.txt\"\r\n", "1")
		+ raw_part("b", "Content-Disposition: form-data; name=\"upper\"; filename=\"u\"\r\nContent-Type:   IMAGE/JPEG; Q=X  \r\n", "2")
		+ raw_part("b", "Content-Disposition: form-data; name=\"wide\"; filename=\"\"\r\nContent-Type: image/\xC3\xA9\r\n", "3")
		+ closing("b");
	const MultipartResult r = parse(type, body);
	CHECK(r.ok());
	CHECK_EQ(r.form.fields.at("a\"b\nc\r%41"), "v");
	CHECK_EQ(r.form.files.at("plain").filename, "x\".txt");
	CHECK_EQ(r.form.files.at("plain").content_type, "text/plain");
	CHECK_EQ(r.form.files.at("upper").content_type, "image/jpeg; q=x");
	CHECK_EQ(r.form.files.at("wide").filename, "");
	CHECK_EQ(r.form.files.at("wide").content_type, "");
}

TEST(multipart_limits, "multipart: parts, header, field, file and body limits are enforced") {
	const std::string type = "multipart/form-data; boundary=b";
	const std::string two = field_part("b", "a", "1") + field_part("b", "c", "2") + closing("b");
	const std::string three = field_part("b", "a", "1") + field_part("b", "c", "2") + field_part("b", "d", "3") + closing("b");
	MultipartLimits limits;
	limits.max_parts = 2;
	CHECK(status_of(type, two, limits) == MultipartStatus::ok);
	CHECK(status_of(type, three, limits) == MultipartStatus::too_many_parts);

	MultipartLimits header;
	header.max_part_header_bytes = 20;
	CHECK(status_of(type, two, header) == MultipartStatus::header_too_large);

	MultipartLimits field;
	field.max_field_bytes = 3;
	CHECK(status_of(type, field_part("b", "a", "abc") + closing("b"), field) == MultipartStatus::ok);
	CHECK(status_of(type, field_part("b", "a", "abcd") + closing("b"), field) == MultipartStatus::field_too_large);

	MultipartLimits file;
	file.max_file_bytes = 3;
	const auto file_body = [](const std::string& content) {
		return raw_part("b", "Content-Disposition: form-data; name=\"f\"; filename=\"f\"\r\n", content) + closing("b");
	};
	CHECK(status_of(type, file_body("abc"), file) == MultipartStatus::ok);
	CHECK(status_of(type, file_body("abcd"), file) == MultipartStatus::file_too_large);

	MultipartLimits body;
	body.max_body_bytes = two.size();
	CHECK(status_of(type, two, body) == MultipartStatus::ok);
	body.max_body_bytes = two.size() - 1;
	CHECK(status_of(type, two, body) == MultipartStatus::body_too_large);
}

TEST(multipart_adversarial_search, "multipart: delimiter search stays linear for a 70-byte boundary and near-miss bodies") {
	//Boyer–Moore–Horspool では 本文長 × 区切り長 になる形。結果の状態だけを確かめる
	const std::string boundary(70, 'a');
	const std::string type = "multipart/form-data; boundary=" + boundary;
	MultipartLimits limits;
	limits.max_body_bytes = std::size_t{8} << 20;
	limits.max_file_bytes = std::size_t{8} << 20;
	const std::string file_head = "Content-Disposition: form-data; name=\"f\"; filename=\"f\"\r\n";

	const std::string all_a(std::size_t{4} << 20, 'a');
	CHECK(status_of(type, all_a, limits) == MultipartStatus::malformed);
	const MultipartResult long_file = parse(type, raw_part(boundary, file_head, all_a) + closing(boundary), limits);
	CHECK(long_file.ok());
	CHECK_EQ(long_file.form.files.at("f").length, all_a.size());
	CHECK(status_of(type, "--" + boundary + "\r\n" + file_head + "\r\n" + all_a, limits) == MultipartStatus::malformed);

	//区切りの最後の 1 バイトだけが違う候補を並べる
	const std::string near_miss = "\r\n--" + boundary.substr(0, 69) + "b";
	std::string content;
	while (content.size() < (std::size_t{2} << 20)) content += near_miss;
	const MultipartResult near_miss_result = parse(type, raw_part(boundary, file_head, content) + closing(boundary), limits);
	CHECK(near_miss_result.ok());
	CHECK_EQ(near_miss_result.form.files.at("f").length, content.size());
	const std::string all_cr(std::size_t{2} << 20, '\r');
	CHECK(parse(type, raw_part(boundary, file_head, all_cr) + closing(boundary), limits).ok());
}

TEST(multipart_budget, "multipart: input_budget is charged per part before copying") {
	const std::string type = "multipart/form-data; boundary=b";
	const std::string body = field_part("b", "a", "xyz")
		+ raw_part("b", "Content-Disposition: form-data; name=\"f\"; filename=\"n.txt\"\r\n", "data")
		+ closing("b");

	lorica::input_budget budget(lorica::budget_limits{ 100, 10, 100, 0 });
	CHECK(portus::parse_multipart_form_data(type, body, MultipartLimits(), budget).ok());
	//文字欄: 名前 1 + 値 3 = 4 バイト、確保 3。ファイル: 名前 1 x 2 + filename 5 + 型 "text/plain" 10 = 17 バイト、確保 5
	CHECK_EQ(budget.remaining().bytes, 100U - 4U - 17U);
	CHECK_EQ(budget.remaining().elements, 8U);
	CHECK_EQ(budget.remaining().allocations, 92U);

	lorica::input_budget one_element(lorica::budget_limits{ 100, 1, 100, 0 });
	const MultipartResult r = portus::parse_multipart_form_data(type, body, MultipartLimits(), one_element);
	CHECK(r.status == MultipartStatus::budget_exhausted);
	CHECK(r.form.fields.empty());

	lorica::input_budget few_bytes(lorica::budget_limits{ 3, 10, 100, 0 });
	CHECK(portus::parse_multipart_form_data(type, body, MultipartLimits(), few_bytes).status == MultipartStatus::budget_exhausted);
}
