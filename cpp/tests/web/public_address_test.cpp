// Domain: web-source
#include "portus/web/net/host_name.hpp"
#include "portus/web/net/ip_address.hpp"
#include "portus/web/net/web_url.hpp"

#include "check_text.hpp"

using namespace portus::web::net;

namespace {

bool is_public(const char* text) {
	const auto address = parse_ip_address(text);
	return address && is_public_address(*address);
}

std::string href(const char* text) {
	const auto url = parse_web_url(text);
	return url ? url->href() : "!";
}

std::string resolved(const char* reference) {
	const auto url = resolve_web_url(reference, *parse_web_url("https://base.test/dir/page.html?q=1#h"));
	return url ? url->href() : "!";
}

}

TEST(public_address_blocked, "公開のアドレスか: 内側・予約済みの範囲と、それを包んだ IPv6 を断る") {
	for (const char* address : {
		"0.0.0.0", "10.1.2.3", "100.64.0.1", "100.127.255.255", "127.0.0.1", "169.254.169.254", "172.16.0.1", "172.31.255.255", "192.0.0.8", "192.168.1.1",
		"198.18.0.1", "198.19.255.255", "224.0.0.1", "255.255.255.255", "::", "::1", "::1:0:0", "::127.0.0.1", "::ffff:127.0.0.1", "::ffff:10.0.0.1",
		"::ffff:0:192.168.0.1", "64:ff9b::7f00:1", "64:ff9b:1::808:808", "2002:7f00:1::1", "2002:808:808::1", "2001::1", "fc00::1", "fd12::1", "fe80::1", "fec0::1",
		"ff02::1", "4000::1", "1fff::1", "", "localhost", "127.1", "[::1]",
	}) {
		CHECK(!is_public(address));
	}
}

TEST(public_address_allowed, "公開のアドレスか: 範囲のすぐ外は通す") {
	for (const char* address : {
		"8.8.8.8", "9.255.255.255", "11.0.0.0", "100.63.255.255", "100.128.0.0", "172.15.255.255", "172.32.0.0", "192.0.1.0", "192.167.255.255", "198.17.255.255",
		"198.20.0.0", "223.255.255.255", "2606:4700::1111", "2001:4860:4860::8888", "2001:1::1", "2003::1", "3fff::1", "::ffff:8.8.8.8", "64:ff9b::808:808",
	}) {
		CHECK(is_public(address));
	}
}

TEST(web_url_host, "URL: 別の書き方の IPv4 と、日本語のホスト名を 1 つの形にそろえる") {
	CHECK_STR(href("http://2130706433/"), "http://127.0.0.1/");
	CHECK_STR(href("http://0x7f.1/"), "http://127.0.0.1/");
	CHECK_STR(href("http://127。0。0。1/"), "http://127.0.0.1/");
	CHECK_STR(href("https://日本語.jp/パス?質問=答え#印"), "https://xn--wgv71a119e.jp/%E3%83%91%E3%82%B9?%E8%B3%AA%E5%95%8F=%E7%AD%94%E3%81%88#%E5%8D%B0");
	CHECK_STR(href("http://ＥＸ．com/"), "http://ex.com/");
	CHECK_STR(href("http://%E6%97%A5.test/"), "http://xn--wgv.test/");
	CHECK_STR(href("http://bücher.example/"), "http://xn--bcher-kva.example/");
	CHECK_STR(href("http://ПРИВЕТ.рф/"), "http://xn--b1agh1afp.xn--p1ai/");
	CHECK_STR(href("http://😀.test/"), "http://xn--e28h.test/");
	CHECK_STR(href("http://a　b/"), "!");
	CHECK_STR(href("http://a b/"), "!");
	CHECK(!ascii_host_name("\xff.test"));
	CHECK(!ascii_host_name(std::string(3 * 64, '\xE3')));
}

TEST(web_url_relative, "URL: 相対の行き先") {
	CHECK_STR(resolved("../up"), "https://base.test/up");
	CHECK_STR(resolved("//cdn.test/x"), "https://cdn.test/x");
	CHECK_STR(resolved("//日本.test/x"), "https://xn--wgv71a.test/x");
	CHECK_STR(resolved("https:y"), "https://base.test/dir/y");
	CHECK_STR(resolved("http:y"), "http://y/");
	CHECK_STR(resolved("http://[bad/"), "!");
	CHECK_STR(resolved("data:image/png;base64,AA"), "data:image/png;base64,AA");
}
