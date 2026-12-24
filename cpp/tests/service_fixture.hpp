// Domain: service-connection
#pragma once
//サービス間の接続のテストで使う、使い捨ての鍵と、決まりを守らない相手
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "portus/event_loop.hpp"
#include "portus/service_client.hpp"
#include "portus/service_server.hpp"
#include "portus/tcp_conn.hpp"
#include "portus/tls_mutual.hpp"
#include "tls_certificate.hpp"

namespace testing {

inline constexpr portus::ServiceErrorCodes kTestErrors{ .version_unsupported = 0x7001, .unauthenticated = 0x7002, .unavailable = 0x7003 };
inline constexpr const char* kServerName = "excubitor";
inline constexpr const char* kClientName = "concordia";

//互いの鍵を登録した 2 つのサービス
struct ServiceKeys {
	Pem server = make_self_signed(kServerName);
	Pem client = make_self_signed(kClientName);

	std::shared_ptr<const portus::TlsMutualContext> server_tls() const;
	std::shared_ptr<const portus::TlsMutualContext> client_tls() const;
	const char* server_name = kServerName;
	const char* client_name = kClientName;
};

//"service:<名前>" と "user:<名前>" だけを通す検証。"down" を含む資格は unavailable、"throw" は例外
portus::ServiceAuthResult check_test_credentials(const portus::ServiceCredentialsView& credentials);
//service:<name> と、subject が空でなければ user:<subject> を付ける
portus::ServiceCredentialSource test_credentials(std::string name);

portus::ServiceServerOptions server_options(const ServiceKeys& keys);
portus::ServiceClientOptions client_options(const ServiceKeys& keys, int port);

//TLS までは正しく、フレームは好きなバイト列を送る相手
//Thread-safety: thread-compatible
class RawPeer {
public:
	//receive_buffer が 0 でなければ、OS の受信バッファをその大きさに固定する
	RawPeer(const ServiceKeys& keys, int port, int receive_buffer = 0);
	~RawPeer();

	void send(const std::string& bytes);
	void request(std::uint32_t id, const portus::ServiceRequestView& request);
	//届いたフレームを、決めた数だけ待つ。ping は数えない
	std::vector<portus::ServiceFrame> wait_frames(std::size_t count, int timeout_ms = 3000);
	portus::ServiceFrame wait_for(std::uint32_t request_id, int timeout_ms = 3000);	//その番号のものだけを待つ。先に届いたほかの番号は捨てる
	bool wait_closed(int timeout_ms = 3000);
	void pause_read(bool paused);
	void stop_answering_ping() { answer_ping_ = false; }	//つなぐ前か、フレームが届く前に呼ぶ
	void close();

private:
	void on_data(const char* data, std::size_t size);

	portus::LoopThread lt_;
	std::shared_ptr<portus::TcpConn> conn_;
	std::mutex mu_;
	portus::ServiceFrameReader reader_;
	std::vector<portus::ServiceFrame> frames_;
	bool closed_ = false;
	std::atomic<bool> answer_ping_{ true };
};

std::string cbor(const portus::Json& value);
portus::Json from_cbor(std::string_view bytes);

}
