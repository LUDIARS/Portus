// Domain: service-chain
#pragma once
//封筒を、フレームに収まる大きさの本文に分ける (AIFormat protocol/stateful-process-chain.md「push」)
#include <cstddef>
#include <string>
#include <vector>

#include "portus/chain_message.hpp"

namespace portus {

enum class ChainEncoding {
	cbor,	//サービス間のフレーム
	json,	//画面 (HTTPS / WebSocket)
};

//読めない値 (木が受け入れた値なら起きない) は空
std::string encode_chain_envelope(const ChainEnvelope& envelope, ChainEncoding encoding);

//seq の小さい行から詰める。途中の封筒は pending で、seq は入れた最後の行の番号。data と本来の chainState は最後の封筒にだけ入れる
//  行 1 つだけで max_bytes を超えるときは、その行だけの封筒を超えたまま返す (木の max_value_bytes を max_bytes の 1/4 以下にすれば、CBOR では起きない)
std::vector<ChainEnvelope> split_chain_envelope(ChainEnvelope envelope, ChainEncoding encoding, std::size_t max_bytes);

}
