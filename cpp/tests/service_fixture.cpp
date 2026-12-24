// Domain: service-connection
#include "service_fixture.hpp"

#include <chrono>
#include <stdexcept>
#include <utility>

#include "portus/cbor.hpp"
#include "portus/socket.hpp"
#include "test.hpp"

namespace testing {

using namespace portus;

namespace {

std::shared_ptr<const TlsMutualContext> tls(TlsRole role, const Pem& own, const Pem& other, const char* name) {
	auto made = TlsMutualContext::create(role, TlsMutualConfig{
		.certificate_chain_pem = own.certificate,
		.private_key_pem = own.private_key,
		.alpn = std::string(kServiceAlpn),
		.verify_peer = [key = tls_key_sha256(other.certificate).value(), name](const TlsPeerView& peer) -> std::optional<std::string> {
			if (peer.key_sha256 != key) return std::nullopt;
			return name;
		},
	});
	if (!made.context) throw std::runtime_error(made.problem);
	return made.context;
}

std::string after(std::string_view text, std::string_view prefix) {
	return text.substr(0, prefix.size()) == prefix ? std::string(text.substr(prefix.size())) : std::string();
}

}

std::shared_ptr<const TlsMutualContext> ServiceKeys::server_tls() const { return tls(TlsRole::server, server, client, client_name); }
std::shared_ptr<const TlsMutualContext> ServiceKeys::client_tls() const { return tls(TlsRole::client, client, server, server_name); }

ServiceAuthResult check_test_credentials(const ServiceCredentialsView& credentials) {
	if (credentials.service_auth.find("throw") != std::string_view::npos) throw std::runtime_error("verifier failed");
	if (credentials.service_auth.find("down") != std::string_view::npos) return ServiceAuthRefusal::unavailable;
	const ServiceCaller caller{ after(credentials.service_auth, "service:"), after(credentials.subject_auth, "user:") };
	if (caller.service.empty()) return ServiceAuthRefusal::invalid;
	return caller;
}

ServiceCredentialSource test_credentials(std::string name) {
	return [name = std::move(name)](const ServiceCredentialRequest& request) -> std::optional<ServiceCredentials> {
		return ServiceCredentials{ "service:" + name, request.subject.empty() ? std::string() : "user:" + request.subject };
	};
}

ServiceServerOptions server_options(const ServiceKeys& keys) {
	ServiceServerOptions options;
	options.tls = keys.server_tls();
	return options;
}

ServiceClientOptions client_options(const ServiceKeys& keys, int port) {
	ServiceClientOptions options;
	options.host = "127.0.0.1";
	options.port = port;
	options.tls = keys.client_tls();
	options.peer = keys.server_name;
	options.credentials = test_credentials(keys.client_name);
	options.reconnect_min_ms = 20;
	return options;
}

RawPeer::RawPeer(const ServiceKeys& keys, int port, int receive_buffer) {
	int granted = 0;
	const socket_t fd = receive_buffer > 0 ? connect_with_receive_buffer(port, receive_buffer, &granted) : connect_tcp("127.0.0.1", port, 5000);
	set_nonblocking(fd);
	const auto context = keys.client_tls();
	lt_.loop().dispatch_sync([&] {
		conn_ = std::make_shared<TcpConn>(lt_.loop(), fd, 64 * 1024 * 1024);
		conn_->enable_tls_mutual(context);
		conn_->set_on_data([this](const char* data, std::size_t size) { on_data(data, size); });
		conn_->set_on_close([this] {
			std::lock_guard<std::mutex> lock(mu_);
			closed_ = true;
		});
		conn_->start();
	});
}

RawPeer::~RawPeer() {
	close();
}

void RawPeer::close() {
	lt_.loop().dispatch_sync([this] { conn_->close(); });
}

void RawPeer::on_data(const char* data, std::size_t size) {
	std::vector<std::uint32_t> pings;
	{
		std::lock_guard<std::mutex> lock(mu_);
		reader_.append(std::string_view(data, size));
		while (auto frame = reader_.next()) {
			if (frame->kind == ServiceFrameKind::ping) pings.push_back(frame->request_id);
			else frames_.push_back(std::move(*frame));
		}
	}
	if (!answer_ping_.load()) return;
	for (const std::uint32_t id : pings) conn_->write(encode_service_frame(ServiceFrameKind::pong, id, "").value());
}

void RawPeer::send(const std::string& bytes) {
	lt_.loop().dispatch_sync([&] { conn_->write(bytes); });
}

void RawPeer::request(std::uint32_t id, const ServiceRequestView& request) {
	send(encode_service_frame(ServiceFrameKind::request, id, encode_service_request(request).value()).value());
}

void RawPeer::pause_read(bool paused) {
	lt_.loop().dispatch_sync([&] { conn_->pause_read(paused); });
}

std::vector<ServiceFrame> RawPeer::wait_frames(std::size_t count, int timeout_ms) {
	wait_until([&] {
		std::lock_guard<std::mutex> lock(mu_);
		return frames_.size() >= count || closed_;
	}, timeout_ms);
	std::lock_guard<std::mutex> lock(mu_);
	return std::exchange(frames_, {});
}

ServiceFrame RawPeer::wait_for(std::uint32_t request_id, int timeout_ms) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < deadline) {
		for (ServiceFrame& frame : wait_frames(1, 50)) {
			if (frame.request_id == request_id) return std::move(frame);
		}
	}
	report_failure(__FILE__, __LINE__, "no frame for the request id");
	return {};
}

bool RawPeer::wait_closed(int timeout_ms) {
	return wait_until([&] {
		std::lock_guard<std::mutex> lock(mu_);
		return closed_;
	}, timeout_ms);
}

std::string cbor(const Json& value) {
	return cbor_encode(value).bytes.value();
}

Json from_cbor(std::string_view bytes) {
	return cbor_decode(bytes).value.value_or(Json());
}

}
