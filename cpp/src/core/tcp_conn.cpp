// Domain: foundation-runtime
#include "portus/tcp_conn.hpp"

#include <climits>
#include <stdexcept>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>

#include "portus/tls.hpp"
#include "portus/tls_mutual.hpp"
#include "tls_client.hpp"

namespace portus {

//TLS の状態。ソケットとは OpenSSL のメモリ BIO でつなぎ、ソケットの読み書きは今までどおり TcpConn が行う
//  rbio: ソケットから読んだ暗号文を OpenSSL へ渡す。wbio: OpenSSL が作った暗号文を out_ へ移す
struct TcpConn::Tls {
	std::shared_ptr<const void> context;	//SSL より長く生かす
	SSL* ssl = nullptr;
	BIO* rbio = nullptr;
	BIO* wbio = nullptr;
	std::string plain;			//ハンドシェイクが終わるまで待たせる平文
	bool mutual = false;		//相互認証の接続
	bool resume_posted = false;	//読み止めの解除後、OpenSSL 内に残った平文を渡す仕事を積んだ

	~Tls() {
		if (ssl) {
			SSL_free(ssl);	//SSL_set_bio 済みなので rbio / wbio も一緒に解放される
		} else {
			BIO_free(rbio);
			BIO_free(wbio);
		}
	}
};

namespace {

constexpr std::size_t kTlsReadChunk = 16 * 1024;	//TLS レコードの平文の上限と同じ

}

TcpConn::TcpConn(EventLoop& loop, socket_t fd, std::size_t max_buffered) : loop_(loop), fd_(fd), max_buffered_(max_buffered) {}

TcpConn::~TcpConn() {
	if (fd_ != kInvalidSocket) close_socket(fd_);
}

void TcpConn::set_on_data(DataFn fn) {
	on_data_ = std::make_shared<DataFn>(std::move(fn));
}

void TcpConn::set_on_close(CloseFn fn) {
	on_close_ = std::make_shared<CloseFn>(std::move(fn));
}

void TcpConn::set_on_drain(CloseFn fn) {
	on_drain_ = fn ? std::make_shared<CloseFn>(std::move(fn)) : nullptr;
}

void TcpConn::set_on_secure(CloseFn fn) {
	on_secure_ = fn ? std::make_shared<CloseFn>(std::move(fn)) : nullptr;
}

void TcpConn::set_max_buffered(std::size_t max_buffered) {
	max_buffered_ = max_buffered;
}

std::size_t TcpConn::buffered() const {
	return wire_buffered() + (tls_ ? tls_->plain.size() : 0);
}

ssl_st* TcpConn::tls_open(ssl_ctx_st* context, std::shared_ptr<const void> keep) {
	auto tls = std::make_unique<Tls>();
	tls->context = std::move(keep);
	tls->rbio = BIO_new(BIO_s_mem());
	tls->wbio = BIO_new(BIO_s_mem());
	if (!tls->rbio || !tls->wbio) throw std::runtime_error("tls: cannot create session");
	SSL* ssl = SSL_new(context);
	if (!ssl) throw std::runtime_error("tls: cannot create session");
	//空のメモリ BIO を読んだときは「データ待ち」(SSL_ERROR_WANT_READ) にする
	BIO_set_mem_eof_return(tls->rbio, -1);
	SSL_set_bio(ssl, tls->rbio, tls->wbio);
	tls->ssl = ssl;
	tls_ = std::move(tls);
	return ssl;
}

void TcpConn::enable_tls(const std::shared_ptr<const TlsServerContext>& context) {
	if (context) SSL_set_accept_state(tls_open(context->native_handle(), context));
}

void TcpConn::enable_tls_client(const std::shared_ptr<ssl_ctx_st>& context, const std::string& host) {
	SSL* ssl = tls_open(context.get(), context);
	SSL_set_connect_state(ssl);
	if (!tls_expect_host(ssl, host)) throw std::runtime_error(tls_error_text("cannot configure session"));
}

void TcpConn::enable_tls_mutual(const std::shared_ptr<const TlsMutualContext>& context) {
	SSL* ssl = tls_open(context->native_handle(), context);
	tls_->mutual = true;
	//証明書の検証 (TlsMutualContext) が、確かめた相手をここへ入れる。SSL は this より先に無くなる
	if (SSL_set_app_data(ssl, &tls_peer_) != 1) throw std::runtime_error(tls_error_text("cannot configure session"));
	if (context->role() == TlsRole::server) SSL_set_accept_state(ssl);
	else SSL_set_connect_state(ssl);
}

void TcpConn::start() {
	std::shared_ptr<TcpConn> self = shared_from_this();
	loop_.add(fd_, kRead, [self](unsigned events) { self->handle_io(events); });
	//client は、送るものが無くてもこちらからハンドシェイクを始める
	if (tls_ && tls_->mutual && !SSL_is_server(tls_->ssl) && tls_advance(false)) flush();
}

void TcpConn::update_interest() {
	if (closed()) return;
	loop_.set_interest(fd_, (reading_ ? kRead : 0u) | (wire_buffered() > 0 ? kWrite : 0u));
}

void TcpConn::pause_read(bool paused) {
	if (ending_ || peer_eof_) return;
	reading_ = !paused;
	update_interest();
	//TLS では、読み止めている間に届いた平文が OpenSSL の中に残っている。ソケットの事象は二度と来ないので、
	//  ループから改めて渡す (ここで直接渡すと、読み止めを解いた持ち主の処理が入れ子になる)
	if (!paused && tls_) tls_resume_later();
}

void TcpConn::tls_resume_later() {
	if (tls_->resume_posted) return;
	tls_->resume_posted = true;
	std::weak_ptr<TcpConn> weak = shared_from_this();
	loop_.post([weak] {
		auto self = weak.lock();
		if (!self || self->closed() || !self->tls_) return;
		self->tls_->resume_posted = false;
		if (self->reading_ && !self->ending_ && self->tls_advance(true)) self->flush();
	});
}

void TcpConn::write(const std::string& data) {
	std::shared_ptr<TcpConn> keep = shared_from_this();	//途中で閉じて持ち主に手放されても、戻るまで生かす
	if (closed() || write_shut_ || data.empty()) return;
	if (tls_) {
		tls_->plain.append(data);
		if (!tls_advance(false)) return;
	} else {
		//少しずつ送り続ける接続でも、送信済みの先頭部分を溜め続けない。
		if (out_pos_ > 0 && out_pos_ >= wire_buffered()) {
			out_.erase(0, out_pos_);
			out_pos_ = 0;
		}
		out_.append(data);
	}
	flush();
	if (!closed() && buffered() > max_buffered_) close();
}

void TcpConn::tls_take_output() {
	const std::size_t pending = BIO_ctrl_pending(tls_->wbio);
	if (pending == 0) return;
	if (out_pos_ > 0 && out_pos_ >= wire_buffered()) {
		out_.erase(0, out_pos_);
		out_pos_ = 0;
	}
	const std::size_t start = out_.size();
	const int want = pending > static_cast<std::size_t>(INT_MAX) ? INT_MAX : static_cast<int>(pending);
	out_.resize(start + static_cast<std::size_t>(want));
	const int n = BIO_read(tls_->wbio, out_.data() + start, want);
	out_.resize(start + (n > 0 ? static_cast<std::size_t>(n) : 0));
}

bool TcpConn::tls_advance(bool read) {
	std::shared_ptr<TcpConn> keep = shared_from_this();
	Tls& t = *tls_;
	if (!SSL_is_init_finished(t.ssl)) {
		const int r = SSL_do_handshake(t.ssl);
		if (r != 1) {
			const int err = SSL_get_error(t.ssl, r);
			tls_take_output();	//ServerHello などの続き、または失敗を知らせる alert
			if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) return true;
			tls_failure_ = tls_handshake_error(t.ssl);
			flush();
			if (!closed()) close();
			return false;
		}
		//終わるのは届いた暗号文を処理しているとき (ループから直接) だけなので、持ち主の処理は入れ子にならない
		const std::shared_ptr<CloseFn> secure = std::move(on_secure_);
		if (secure && *secure) (*secure)();
		if (closed() || !tls_) return false;
	}

	//ハンドシェイク前に書かれた平文を暗号化する。メモリ BIO への書き込みは止まらない
	while (!t.plain.empty()) {
		const int len = t.plain.size() > static_cast<std::size_t>(INT_MAX) ? INT_MAX : static_cast<int>(t.plain.size());
		const int w = SSL_write(t.ssl, t.plain.data(), len);
		if (w <= 0) {
			ERR_clear_error();
			close();
			return false;
		}
		t.plain.erase(0, static_cast<std::size_t>(w));
	}

	//読めるだけ復号して渡す。読み止め中は OpenSSL の中に残し、解除されたら tls_resume_later で渡す
	char buf[kTlsReadChunk];
	while (read && reading_ && !ending_) {
		const int r = SSL_read(t.ssl, buf, static_cast<int>(sizeof(buf)));
		if (r > 0) {
			deliver(buf, static_cast<std::size_t>(r));
			if (closed() || !tls_) return false;
			continue;
		}
		const int err = SSL_get_error(t.ssl, r);
		if (err == SSL_ERROR_WANT_READ) break;
		if (t.mutual && err == SSL_ERROR_SSL) tls_failure_ = tls_error_text("connection failed");
		ERR_clear_error();
		if (err == SSL_ERROR_ZERO_RETURN) {
			//相手が close_notify を送った。残りの応答を送り切ってから閉じる
			tls_take_output();
			if (wire_buffered() > 0) {
				peer_eof_ = true;
				reading_ = false;
				update_interest();
				return true;
			}
		}
		close();
		return false;
	}
	tls_take_output();
	return true;
}

void TcpConn::flush() {
	while (wire_buffered() > 0) {
		const long n = socket_send(fd_, out_.data() + out_pos_, wire_buffered());
		if (n > 0) {
			out_pos_ += static_cast<std::size_t>(n);
			sent_ += static_cast<std::uint64_t>(n);
			continue;
		}
		if (last_error_would_block()) break;
		close();
		return;
	}
	if (wire_buffered() == 0) {
		out_.clear();
		out_pos_ = 0;
		if (peer_eof_) {
			close();
			return;
		}
		if (ending_ && !write_shut_ && buffered() == 0) {
			write_shut_ = true;
			shutdown_write(fd_);
		}
	}
	update_interest();
}

void TcpConn::end() {
	std::shared_ptr<TcpConn> keep = shared_from_this();
	if (closed() || ending_) return;
	if (tls_) {
		//送り残しを暗号化し、close_notify を足してから送信側を閉じる
		if (!tls_advance(false)) return;
		if (SSL_is_init_finished(tls_->ssl) && tls_->plain.empty()) {
			SSL_shutdown(tls_->ssl);
			ERR_clear_error();
			tls_take_output();
		} else {
			//ハンドシェイク前に閉じる。送れない平文は捨てる
			tls_->plain.clear();
		}
	}
	ending_ = true;
	reading_ = true;
	flush();
}

void TcpConn::close() {
	if (closed()) return;
	std::shared_ptr<TcpConn> keep = shared_from_this();
	loop_.remove(fd_);
	close_socket(fd_);
	fd_ = kInvalidSocket;
	out_.clear();
	out_pos_ = 0;
	tls_.reset();

	std::shared_ptr<CloseFn> cb = std::move(on_close_);
	on_close_.reset();
	on_data_.reset();
	on_drain_.reset();
	on_secure_.reset();
	if (cb && *cb) (*cb)();
}

void TcpConn::deliver(const char* data, std::size_t len) {
	std::shared_ptr<DataFn> cb = on_data_;
	if (cb && *cb) (*cb)(data, len);
}

void TcpConn::handle_io(unsigned events) {
	std::shared_ptr<TcpConn> self = shared_from_this();
	if (closed()) return;

	if (events & kWrite) {
		const bool had_pending = buffered() > 0;
		flush();
		if (closed()) return;
		//ここ (ループから直接) でだけ知らせる。write の中で呼ぶと持ち主の処理が入れ子になる
		std::shared_ptr<CloseFn> drained = on_drain_;
		if (had_pending && buffered() == 0 && drained && *drained) {
			(*drained)();
			if (closed()) return;
		}
	}
	if (!(events & (kRead | kError))) return;
	if (!reading_) {
		//読み止め中に来るのはエラーか切断だけ
		if (events & kError) close();
		return;
	}

	char buf[65536];
	const long n = socket_recv(fd_, buf, sizeof(buf));
	if (n > 0) {
		if (ending_) return;
		if (!tls_) {
			deliver(buf, static_cast<std::size_t>(n));
			return;
		}
		//暗号文は 1 回 64 KB まで。溜めずにすぐ OpenSSL が消費する (TLS として壊れた入力はそこで閉じる)
		if (BIO_write(tls_->rbio, buf, static_cast<int>(n)) != static_cast<int>(n)) {
			close();
			return;
		}
		if (tls_advance(true)) flush();
		return;
	}
	if (n < 0 && last_error_would_block()) return;
	if (n == 0 && wire_buffered() > 0) {
		//相手は送信側だけ閉じた。残りの応答を送り切ってから閉じる
		peer_eof_ = true;
		reading_ = false;
		update_interest();
		return;
	}
	close();
}

}
