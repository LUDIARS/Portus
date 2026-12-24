// Domain: http-server
#pragma once

#include "portus/http_websocket.hpp"

namespace portus::detail {

enum class UpgradeDisposition { Http, BadRequest, WebSocket };

bool valid_websocket_upgrade_options(const WebSocketUpgradeOptions& options);
//設定したパスへの Upgrade: websocket の要求か (正しいハンドシェイクかは見ない)
bool is_websocket_upgrade_target(const RequestHead& head, std::string_view path);
UpgradeDisposition inspect_websocket_upgrade(const RequestHead& head, std::string_view path, std::size_t body_length);

//アップグレード済み接続の追跡。実際の接続の寿命は WebSocket と TcpConn が管理する。
class UpgradedWebSockets {
public:
	std::size_t live_count();
	void adopt(EventLoop& loop, const WebSocketUpgradeOptions& options, const std::shared_ptr<TcpConn>& tcp,
		const RequestHead& head, const Json& authorization, std::string_view unread);
	void going_away();	//正常停止の始め。生きている接続に 1001 を送る (相手が応じて閉じ切ると live_count から外れる)
	void close();

private:
	std::vector<std::weak_ptr<WebSocket>> sockets_;
};

}
