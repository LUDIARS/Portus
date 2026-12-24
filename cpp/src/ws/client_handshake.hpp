// Domain: realtime-socket
#pragma once
//WebSocket クライアントのハンドシェイク: 設定の検証と要求の組み立て、101 応答の検証 (src 内部専用)
#include <optional>
#include <string>
#include <vector>

#include "portus/http_message.hpp"
#include "portus/url.hpp"
#include "portus/ws.hpp"

namespace portus {

//送ったハンドシェイク。応答の照合に使う
struct ClientHandshake {
	std::string key;						//Sec-WebSocket-Key
	std::string request;					//送るヘッダ部 (空行まで)
	std::vector<std::string> protocols;		//提示したサブプロトコル
};

//設定を検証して要求を組み立てる。鍵はここで作る。
//  不正なサブプロトコル・ヘッダ、要求が kMaxClientHandshakeBytes を超えるときは std::invalid_argument
ClientHandshake prepare_client_handshake(const Url& url, const WebSocketClientOptions& options);

//101 応答を検証する。受け入れられなければ理由を返す (理由に相手の値は含めない)
std::optional<std::string> check_server_handshake(const ResponseHead& head, const ClientHandshake& sent);

}
