// Domain: web-source
#pragma once
//公開の http(s) の URL へ 1 往復する
//  名前を引くのは 1 度だけ。公開でないアドレスが 1 つでも混ざっていれば断り、調べたアドレスそのものへつなぐ
#include <functional>
#include <string>
#include <string_view>

#include "portus/http_message.hpp"

#include "portus/web/net/lookup.hpp"
#include "portus/web/net/patience.hpp"
#include "portus/web/net/pinned_connection.hpp"
#include "portus/web/net/response_reader.hpp"
#include "portus/web/net/web_url.hpp"

namespace portus::web::net {

//外とのつながり。テストのときだけ差し替える
struct PublicNetwork {
	HostLookup lookup = system_lookup;
	Connector connect = connect_to;
};

struct HopResponse {
	int status = 0;
	portus::Headers headers;
	std::string body;		//2xx のときだけ
};

//見出しを見て、本文を読むかを決める
using BodyFilter = std::function<bool(const portus::Headers&)>;

//url の行き先のアドレス。取りに行ってはいけない URL なら BlockedUrlError
[[nodiscard]] IpAddress resolve_public_address(const WebUrl& url, const HostLookup& lookup);

//GET を 1 つ送る。転送 (3xx) には従わず、見出しだけを返す。次の行き先へは、もう一度これを呼ぶ (そこでまた調べられる)
[[nodiscard]] HopResponse fetch_public_hop(const WebUrl& url, const portus::HeaderList& headers, const BodyLimit& limit, const Patience& patience,
	const PublicNetwork& network = {}, const BodyFilter& wants_body = {});

//POST を 1 つ送り、状態だけを返す。行き先の調べ方は上と同じ
[[nodiscard]] int post_public_hop(const WebUrl& url, const portus::HeaderList& headers, std::string_view body, const Patience& patience, const PublicNetwork& network = {});

}
