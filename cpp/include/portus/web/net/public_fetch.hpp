// Domain: web-source
#pragma once
//利用者や外から来た URL の文字列 (HTML・フィード・JSON) を安全に取る
//  転送は 5 回まで。転送のたびに行き先のアドレスを調べ直す。応答の大きさと、全体に掛ける時間に上限がある
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

#include "portus/http_message.hpp"

#include "portus/web/net/patience.hpp"
#include "portus/web/net/public_hop.hpp"

namespace portus::web::net {

struct PublicFetchOptions {
	std::chrono::milliseconds timeout{ 30'000 };		//転送を含めた全体
	std::size_t max_bytes = 4 * 1024 * 1024;
	bool is_cut = false;					//max_bytes を超えたら、失敗にせず頭だけを使う
	BodyFilter wants_body;					//無指定なら必ず読む
	std::optional<std::string> accept;
	std::optional<std::string> accept_language;
	std::optional<std::string> user_agent;
	portus::HeaderList extra_headers;		//別の出所へ転送されたら送らない (鍵が入っていることがある)
	CancelFlag cancel;
};

//転送を追った先の応答。状態は 3xx 以外の何でもあり得る
struct PublicResponse {
	int status = 0;
	portus::Headers headers;
	std::string body;				//2xx のときだけ。届いたバイト列のまま
	std::string final_url;
};

struct PublicText {
	std::string text;				//UTF-8 に直したもの
	std::string final_url;
	std::string content_type;
};

//失敗は FetchError か LookupError
[[nodiscard]] PublicResponse fetch_public(const std::string& url, const PublicFetchOptions& options = {}, const PublicNetwork& network = {});
//2xx でないものと、知らない文字コードも失敗にする
[[nodiscard]] PublicText fetch_public_text(const std::string& url, const PublicFetchOptions& options = {}, const PublicNetwork& network = {});

}
