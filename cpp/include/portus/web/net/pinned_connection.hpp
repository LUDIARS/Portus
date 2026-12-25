// Domain: web-source
#pragma once
//調べ終わったアドレスへの、1 本の接続。名前は引き直さない
//  (Portus の fetch は中で名前を引くので、調べたあとに別のアドレスへすり替えられる余地が残る)
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "portus/socket.hpp"

#include "portus/web/net/ip_address.hpp"
#include "portus/web/net/patience.hpp"

struct ssl_st;

namespace portus::web::net {

//つなぎ終わったソケット (非ブロッキング) を返す。失敗は FetchError
using Connector = std::function<portus::socket_t(const IpAddress& address, int port, const Patience& patience)>;

[[nodiscard]] portus::socket_t connect_to(const IpAddress& address, int port, const Patience& patience);

class PinnedConnection {
public:
	//socket を引き取る
	PinnedConnection(portus::socket_t socket, Patience patience);
	~PinnedConnection();
	PinnedConnection(const PinnedConnection&) = delete;
	PinnedConnection& operator=(const PinnedConnection&) = delete;

	//ここから先を TLS で包む。証明書は host (元の URL の名前) のものかまで確かめる
	void start_tls(const std::string& host);

	void write(std::string_view data);
	//届いた分を読む。相手が閉じたら 0
	[[nodiscard]] std::size_t read(char* buffer, std::size_t size);

private:
	struct SslDeleter {
		void operator()(ssl_st* ssl) const;
	};

	void wait_for(unsigned interest) const;
	//SSL_get_error が「待て」と言えば待つ。失敗なら FetchError
	void wait_or_fail(int result, const char* what) const;

	portus::socket_t socket_;
	Patience patience_;
	std::unique_ptr<ssl_st, SslDeleter> ssl_;
};

}
