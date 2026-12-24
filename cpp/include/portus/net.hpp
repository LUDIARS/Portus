// Domain: external-clients
#pragma once
//外部 API 呼び出し用の HTTP(S) クライアント。タイムアウト・リダイレクト禁止・応答サイズ上限・証明書検証を揃える
//呼び出しは完了まで戻らない (ハンドラ = ワーカースレッドから呼ぶ。イベントループからは呼ばない)
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

#include "portus/http_message.hpp"
#include "portus/json.hpp"

namespace portus {

//取り消しの印。どのスレッドから true にしてもよい。1 つの印を複数の呼び出しで共有してよい (停止時にまとめて打ち切る)
using FetchCancelFlag = std::shared_ptr<const std::atomic<bool>>;

struct FetchRequest {
	std::string method = "GET";
	HeaderList headers;
	std::string body;
	int timeout_ms = 120000;	//接続から応答を読み切るまでの合計
	std::size_t max_response_bytes = 16 * 1024 * 1024;
	std::string ca_file;		//https の検証に使う CA (PEM)。空なら OS / OpenSSL の既定
	//true なら 3xx (304 以外) を FetchError にせず、status と headers (Location を含む) だけを返す。本文は読まない。
	//転送先に従うかは呼び出し側が決める (転送先のホストを確かめてから、もう一度 fetch する)
	bool return_redirects = false;
	//true なら、応答の頭を受け取った時点で status と headers だけを返す。本文は読まないので、途中で切れても失敗にしない。
	//  相手が受け付けたかどうかだけを知りたい送信向け (Node の fetch は、本文を読まなければ頭の時点で終わる)
	bool ignore_body = false;
	//立つと、接続・TLS ハンドシェイク・送信・受信の待ちから kFetchCancelCheckMs 以内に FetchCancelled で戻る。
	//  null なら取り消さない (timeout_ms だけで打ち切る)。名前解決 (getaddrinfo) の最中は止められず、解決後に気付く
	FetchCancelFlag cancel;
};

//取り消しの印を見る間隔 (待ちをこの長さに区切る)。印が無い呼び出しは区切らない
constexpr int kFetchCancelCheckMs = 20;

struct FetchResponse {
	int status = 0;
	Headers headers;
	std::string body;
	bool ok() const { return status >= 200 && status < 300; }
};

//通信の失敗・時間切れ・証明書の検証失敗・リダイレクト応答
class FetchError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

//FetchRequest::cancel が立ったので打ち切った。FetchError の一種なので、時間切れと同じに扱う呼び出し側は FetchError で受ければよい
class FetchCancelled : public FetchError {
public:
	FetchCancelled() : FetchError("cancelled") {}
};

//http:// / https:// へ 1 往復する。リダイレクトには従わない (3xx は FetchError。return_redirects なら応答の頭だけを返す)
//  始める前に cancel が立っていれば、接続せずに FetchCancelled
FetchResponse fetch(const std::string& url, const FetchRequest& request = {});

//2xx 以外の応答
class HttpError : public std::runtime_error {
public:
	HttpError(const std::string& message, int status_, std::string body_) : std::runtime_error(message), status(status_), body(std::move(body_)) {}
	int status;
	std::string body;	//先頭 500 バイトまで
};

struct JsonRequest {
	std::string method;			//空なら body の有無で POST / GET
	HeaderList headers;
	std::optional<Json> body;
	int timeout_ms = 120000;
	std::string ca_file;
	FetchCancelFlag cancel;		//FetchRequest::cancel と同じ
};

//JSON を送って JSON を受ける。2xx 以外は HttpError、空の応答は null
Json fetch_json(const std::string& url, const JsonRequest& request = {});

//URL パスに埋め込む識別子 (モデル名など) を検証する。[A-Za-z0-9._:-]{1,128} 以外は std::invalid_argument
std::string path_segment(const std::string& value, const std::string& name);

}
