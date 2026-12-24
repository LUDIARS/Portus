// Domain: foundation-runtime
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "portus/event_loop.hpp"

struct ssl_ctx_st;
struct ssl_st;

namespace portus {

class TlsMutualContext;
class TlsServerContext;

//相互認証の TLS で確かめた相手
struct TlsPeer {
	std::string name;		//verify_peer の答え (サービスコードなど)
	std::string key_sha256;	//公開鍵の指紋。資格情報が接続の鍵に結び付いているかを照合する
};

//接続済みソケット 1 本の非ブロッキング入出力。全メソッドはループスレッドから呼ぶ
//  送信待ちが max_buffered を超えたら (遅い相手にメモリを取られないよう) 切断する
class TcpConn : public std::enable_shared_from_this<TcpConn> {
public:
	using DataFn = std::function<void(const char* data, std::size_t len)>;
	using CloseFn = std::function<void()>;

	TcpConn(EventLoop& loop, socket_t fd, std::size_t max_buffered);
	~TcpConn();
	TcpConn(const TcpConn&) = delete;
	TcpConn& operator=(const TcpConn&) = delete;

	void set_on_data(DataFn fn);	//実行中のコールバックから差し替えてもよい
	void set_on_close(CloseFn fn);	//閉じたときに 1 回だけ呼ばれる
	void set_on_drain(CloseFn fn);	//溜まっていた送信待ちを送り切ったとき (write の中では呼ばない)
	void set_max_buffered(std::size_t max_buffered);	//プロトコル切り替え後の送信待ち上限

	//start の前に呼ぶ。以後の入出力は TLS (サーバ側) で包まれ、on_data には復号した平文が届く
	//  ハンドシェイクの失敗・TLS として壊れた入力は close する
	void enable_tls(const std::shared_ptr<const TlsServerContext>& context);
	//start の前に呼ぶ。クライアント側の TLS で包む。証明書を検証し、host (名前か IP アドレス) と一致しなければ閉じる
	//  context は検証を有効にしたもの (tls_client_context)。準備できなければ std::runtime_error
	void enable_tls_client(const std::shared_ptr<ssl_ctx_st>& context, const std::string& host);
	//start の前に呼ぶ。両端が証明書を示し合う TLS で包む。向き (client / server) は context が決める。準備できなければ std::runtime_error
	//  client のハンドシェイクは、相手がこちらの証明書を確かめる前に終わる。断られたときは、set_on_secure の後に閉じる
	void enable_tls_mutual(const std::shared_ptr<const TlsMutualContext>& context);
	void set_on_secure(CloseFn fn);	//TLS のハンドシェイクが終わったときに 1 回。どの on_data よりも前
	bool tls() const { return tls_ != nullptr; }
	const TlsPeer& tls_peer() const { return tls_peer_; }	//相互認証の相手。ハンドシェイクが終わるまでは使わない
	//TLS のハンドシェイクで閉じたときの理由。ほかの理由で閉じたなら空
	//  相互認証の接続では、ハンドシェイクの後に TLS の誤りか警告 (証明書を断られたなど) で閉じたときも入る
	const std::string& tls_failure() const { return tls_failure_; }

	void start();
	void write(const std::string& data);
	void pause_read(bool paused);
	void end();		//送り切ってから送信側を閉じ、相手が閉じるのを待つ (以後の受信は捨てる)
	void close();	//すぐ閉じる

	bool closed() const { return fd_ == kInvalidSocket; }
	std::size_t buffered() const;	//まだ相手へ渡していない量 (TLS なら暗号化前の平文を含む)
	std::uint64_t sent_bytes() const { return sent_; }	//これまでに OS へ渡した量。送信が進んでいるかを見る

private:
	struct Tls;

	void handle_io(unsigned events);
	void flush();
	void update_interest();
	std::size_t wire_buffered() const { return out_.size() - out_pos_; }
	void deliver(const char* data, std::size_t len);
	//TLS: ハンドシェイクを進め、平文の送信待ちを暗号化する。read なら読めるだけ復号して on_data へ渡す
	//  (write / end からは read = false。on_data の中から呼ばれても入れ子で渡さない)。false なら閉じた
	bool tls_advance(bool read);
	void tls_take_output();
	ssl_st* tls_open(ssl_ctx_st* context, std::shared_ptr<const void> keep);
	void tls_resume_later();

	EventLoop& loop_;
	socket_t fd_;
	std::size_t max_buffered_;
	std::shared_ptr<DataFn> on_data_;
	std::shared_ptr<CloseFn> on_close_;
	std::shared_ptr<CloseFn> on_drain_;
	std::shared_ptr<CloseFn> on_secure_;
	std::string out_;
	std::size_t out_pos_ = 0;
	std::uint64_t sent_ = 0;
	bool reading_ = true;
	bool ending_ = false;
	bool write_shut_ = false;
	bool peer_eof_ = false;
	std::unique_ptr<Tls> tls_;
	std::string tls_failure_;
	TlsPeer tls_peer_;
};

}
