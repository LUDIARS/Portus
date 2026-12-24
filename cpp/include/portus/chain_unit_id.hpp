// Domain: service-chain
#pragma once
//ステートフルプロセスチェーンの識別子と名前の形 (AIFormat protocol/stateful-process-chain.md)
//  単位の識別は 1(\.[1-9][0-9]{0,2}){0,7}。親と深さは文字列から決まる
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace portus {

inline constexpr std::size_t kChainMaxDepth = 8;		//根が 1
inline constexpr std::size_t kChainMaxUnits = 256;		//サービスをまたいだ合計
inline constexpr std::size_t kChainMaxChildren = 999;	//番号の桁

bool chain_unit_valid(std::string_view unit);
//以下は chain_unit_valid な値を渡す
std::size_t chain_unit_depth(std::string_view unit);
std::string_view chain_unit_parent(std::string_view unit);	//根なら空
unsigned chain_unit_number(std::string_view unit);			//最後の番号
bool chain_unit_is_under(std::string_view unit, std::string_view ancestor);	//ancestor 自身は含まない
//番号順 (1.2 は 1.10 より前)。親は子より前
bool chain_unit_before(std::string_view a, std::string_view b);
//深さか番号の上限を超えるなら空
std::optional<std::string> chain_unit_child(std::string_view parent, std::size_t number);

bool chain_id_valid(std::string_view id);		//[A-Za-z0-9][A-Za-z0-9._-]{0,95}
bool chain_name_valid(std::string_view name);	//[a-z][a-z0-9-]{0,47}

}
