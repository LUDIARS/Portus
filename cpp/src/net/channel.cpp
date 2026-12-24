// Domain: external-clients
#include "channel.hpp"

#include <openssl/err.h>
#include <openssl/ssl.h>

#include "../core/tls_client.hpp"
#include "cancel_wait.hpp"
#include "portus/net.hpp"

namespace portus {

Channel::Channel(const std::string& host, int port, bool tls, const std::string& ca_file, Deadline deadline, const std::atomic<bool>* cancel)
	: deadline_(deadline), cancel_(cancel) {
	const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
	if (left <= 0) throw FetchError("timeout");
	fd_ = connect_until(host, port, deadline, cancel);	//失敗は FetchError、取り消しは FetchCancelled
	if (!tls) return;

	try {
		//使い終わるまで SSL_CTX を生かすのは SSL (SSL_new が参照を数える)
		SSL* ssl = SSL_new(tls_client_context(ca_file).get());
		if (!ssl) throw FetchError("tls: cannot create session");
		ssl_ = ssl;

		//証明書の名前が接続先と一致することまで検証する
		//  SSL_set_fd は int を取る。Windows の SOCKET は 64 ビットの型だが、値はカーネルのハンドルで、
		//  32 ビットと 64 ビットのプロセス間で受け渡せるよう上位が符号拡張になる (下位 32 ビットで足りる) と OS が保証している。
		//  OpenSSL 自身も Windows のソケットを int で持つので、この変換で値は失われない
		if (SSL_set_fd(ssl, static_cast<int>(fd_)) != 1 || !tls_expect_host(ssl, host)) {
			throw FetchError("tls: cannot configure session");
		}
		for (;;) {
			ERR_clear_error();
			const int r = SSL_connect(ssl);
			if (r == 1) break;
			const int err = SSL_get_error(ssl, r);
			if (err == SSL_ERROR_WANT_READ) wait(kRead);
			else if (err == SSL_ERROR_WANT_WRITE) wait(kWrite);
			else throw FetchError(tls_handshake_error(ssl));
		}
	} catch (const FetchError&) {
		release();
		throw;
	} catch (const std::exception& ex) {
		release();
		throw FetchError(ex.what());	//CA を読めない
	}
}

Channel::~Channel() {
	if (ssl_) {
		SSL_shutdown(static_cast<SSL*>(ssl_));	//close_notify を送るだけ。返事は待たない
	}
	release();
}

void Channel::release() {
	if (ssl_) SSL_free(static_cast<SSL*>(ssl_));
	ssl_ = nullptr;
	close_socket(fd_);
}

void Channel::wait(unsigned interest) {
	wait_socket_until(fd_, interest, deadline_, cancel_);
}

void Channel::write_all(const std::string& data) {
	std::size_t sent = 0;
	while (sent < data.size()) {
		throw_if_cancelled(cancel_);	//送信が詰まらずに進む間も印を見る
		if (ssl_) {
			ERR_clear_error();
			const int n = SSL_write(static_cast<SSL*>(ssl_), data.data() + sent, static_cast<int>(data.size() - sent));
			if (n > 0) {
				sent += static_cast<std::size_t>(n);
				continue;
			}
			const int err = SSL_get_error(static_cast<SSL*>(ssl_), n);
			if (err == SSL_ERROR_WANT_READ) wait(kRead);
			else if (err == SSL_ERROR_WANT_WRITE) wait(kWrite);
			else throw FetchError(tls_error_text("write failed"));
		} else {
			const long n = socket_send(fd_, data.data() + sent, data.size() - sent);
			if (n > 0) {
				sent += static_cast<std::size_t>(n);
				continue;
			}
			if (!last_error_would_block()) throw FetchError("connection closed while sending");
			wait(kWrite);
		}
	}
}

std::size_t Channel::read(char* buf, std::size_t len) {
	for (;;) {
		throw_if_cancelled(cancel_);	//相手が途切れずに送り続ける間も印を見る (待ちに入らないと wait では気付けない)
		if (ssl_) {
			ERR_clear_error();
			const int n = SSL_read(static_cast<SSL*>(ssl_), buf, static_cast<int>(len));
			if (n > 0) return static_cast<std::size_t>(n);
			const int err = SSL_get_error(static_cast<SSL*>(ssl_), n);
			if (err == SSL_ERROR_ZERO_RETURN) return 0;
			if (err == SSL_ERROR_WANT_READ) wait(kRead);
			else if (err == SSL_ERROR_WANT_WRITE) wait(kWrite);
			else throw FetchError(tls_error_text("read failed"));	//close_notify 無しの切断もここ (途中で切られた応答を完全なものとして扱わない)
		} else {
			const long n = socket_recv(fd_, buf, len);
			if (n >= 0) return static_cast<std::size_t>(n);
			if (!last_error_would_block()) throw FetchError("connection reset");
			wait(kRead);
		}
	}
}

}
