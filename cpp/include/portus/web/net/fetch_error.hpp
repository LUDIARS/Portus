// Domain: web-source
#pragma once
//外の URL を取るときの失敗。文面は利用者にそのまま見える
#include <stdexcept>

namespace portus::web::net {

class FetchError : public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

//取りに行かないと決めたもの (公開でないアドレスなど)
class BlockedUrlError : public FetchError {
public:
	using FetchError::FetchError;
};

//時間切れか、サーバの停止による打ち切り
class FetchAborted : public FetchError {
public:
	FetchAborted() : FetchError("The operation was aborted") {}
};

}
