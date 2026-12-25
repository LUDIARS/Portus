// Domain: service-chain
#pragma once
//JSON で運ぶ形の、画面と子プロセスに共通の読み書き
#include <string>
#include <string_view>

#include "message_fields.hpp"
#include "portus/chain_json.hpp"

namespace portus::chain_detail {

//error の項目を足す。画面の本文では error の中、ほかでは type と同じ段に置く
void put_notice(Json& to, const ChainNotice& notice);
ChainNotice notice_of(const ChainOutgoing& frame);

//{"type":"<type>",<extra>"envelope":<封筒>} 。封筒は台帳が書いた JSON をそのまま入れる
std::string wrap_envelope(std::string_view type, std::string_view extra, std::string_view envelope);

bool refusal_code_valid(std::string_view text);
bool notice_message_valid(std::string_view text);

//中で起きた例外を、読めなかったこととして返す
template <class T, class Read>
ChainParsed<T> read_safely(Read read) noexcept {
	try {
		return read();
	} catch (...) {
		ChainParsed<T> out;
		out.problem = "failed";	//短い文字列なので確保しない
		return out;
	}
}

}
