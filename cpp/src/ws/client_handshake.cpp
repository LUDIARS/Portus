// Domain: realtime-socket
#include "client_handshake.hpp"

#include <lorica/input_budget.hpp>

#include <algorithm>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "portus/util.hpp"

namespace portus {

namespace {

constexpr std::string_view kSecWebSocketPrefix = "sec-websocket-";

//接続処理が決めるヘッダ。利用側が足すと、鍵・拡張・本文の長さなどハンドシェイクの意味が変わる
bool reserved_header(std::string_view lower_name) {
	static constexpr std::string_view kReserved[] = { "host", "connection", "upgrade", "content-length", "transfer-encoding" };
	if (std::find(std::begin(kReserved), std::end(kReserved), lower_name) != std::end(kReserved)) return true;
	return lower_name.substr(0, kSecWebSocketPrefix.size()) == kSecWebSocketPrefix;
}

//RFC 6455 4.1: サブプロトコルは RFC 2616 の token。ヘッダ名と同じ文字種 (tchar の 1 文字以上) なので同じ検査を使う
bool is_token(std::string_view value) {
	return is_valid_header_name(value);
}

//値は秘密 (JWT など) のことがあるので、例外の文に入れない
void check_extra_header(const std::string& name, const std::string& value) {
	if (!is_valid_header_name(name) || !is_valid_header_value(value)) throw std::invalid_argument("invalid websocket header");
	if (reserved_header(to_lower(name))) throw std::invalid_argument("websocket header " + name + " is set by the client");
}

//上限付きで要求を書き足す。書き足す前に長さを予算から引くので、上限を超える文字列は作らない
class HandshakeWriter {
public:
	HandshakeWriter() : budget_(lorica::budget_limits{ .bytes = kMaxClientHandshakeBytes, .elements = 0, .allocations = 0, .depth = 0 }) {}

	void append(std::string_view part) {
		if (!budget_.consume(part.size(), 0, 0)) throw std::invalid_argument("websocket handshake request too large");
		out_.append(part);
	}

	void header(std::string_view name, std::string_view value) {
		append(name);
		append(": ");
		append(value);
		append("\r\n");
	}

	std::string take() { return std::move(out_); }

private:
	lorica::input_budget budget_;
	std::string out_;
};

//検証しながら書く。重複は大文字小文字を区別せずに見る (Node の WebSocket (undici) は "bearer" と "Bearer" も重複として投げる)
//  重複の表に写すのは予算から引いて書けた値だけなので、表の大きさも要求の上限で止まる
void write_protocols(HandshakeWriter& writer, const std::vector<std::string>& protocols) {
	if (protocols.empty()) return;
	writer.append("Sec-WebSocket-Protocol: ");
	std::set<std::string> seen;
	for (std::size_t i = 0; i < protocols.size(); ++i) {
		const std::string& protocol = protocols[i];
		if (!is_token(protocol)) throw std::invalid_argument("invalid websocket subprotocol");
		if (i > 0) writer.append(", ");
		writer.append(protocol);
		if (!seen.insert(to_lower(protocol)).second) throw std::invalid_argument("duplicate websocket subprotocol");
	}
	writer.append("\r\n");
}

}

ClientHandshake prepare_client_handshake(const Url& url, const WebSocketClientOptions& options) {
	ClientHandshake out;
	out.key = generate_key();

	HandshakeWriter writer;
	writer.append("GET ");
	writer.append(url.target);
	writer.append(" HTTP/1.1\r\n");
	writer.header("Host", url.host_header());
	writer.header("Connection", "Upgrade");
	writer.header("Upgrade", "websocket");
	writer.header("Sec-WebSocket-Version", "13");
	writer.header("Sec-WebSocket-Key", out.key);
	write_protocols(writer, options.protocols);
	for (const auto& kv : options.headers) {
		check_extra_header(kv.first, kv.second);
		writer.header(kv.first, kv.second);
	}
	writer.append("\r\n");

	out.request = writer.take();
	out.protocols = options.protocols;
	return out;
}

std::optional<std::string> check_server_handshake(const ResponseHead& head, const ClientHandshake& sent) {
	if (head.status != 101) return "unexpected response " + std::to_string(head.status);
	if (head.headers.get("sec-websocket-accept") != accept_key(sent.key)) return std::string("invalid Sec-WebSocket-Accept");

	//提示したのに選ばれなかった (見出しが無い) ときは失敗。WHATWG の WebSocket (Node の undici) と同じく、
	//  認証を兼ねるサブプロトコル (Cernere の bearer) を相手が受けたと確かめられない接続を開かない。何も提示していなければ見出し無しで開く
	const std::size_t selected_count = head.headers.count("sec-websocket-protocol");
	if (selected_count == 0) {
		if (sent.protocols.empty()) return std::nullopt;
		return std::string("invalid Sec-WebSocket-Protocol");
	}
	const std::string selected = head.headers.get("sec-websocket-protocol");
	const bool offered = std::find(sent.protocols.begin(), sent.protocols.end(), selected) != sent.protocols.end();
	if (selected_count > 1 || !offered) return std::string("invalid Sec-WebSocket-Protocol");
	return std::nullopt;
}

}
