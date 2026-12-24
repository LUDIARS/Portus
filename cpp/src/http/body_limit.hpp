// Domain: http-server
#pragma once
//本文上限の決め方と設定の検査 (src 内部専用)。上限を書いていない経路の既定と、経路に書ける最大値を分けて持つ
#include <cstddef>
#include <vector>

#include "portus/http.hpp"

namespace portus::detail {

//RouteDef::max_body_bytes に書ける最大値 (max_route_body_bytes、無ければ max_body_bytes)
std::size_t route_body_cap(const HttpServerOptions& options);

//上限の設定を検査する。max_route_body_bytes が max_body_bytes 未満、または経路の上限が最大値を超えたら std::invalid_argument
//  経路の上限を黙って切ると、設定した上限と実際に受ける大きさが食い違う (設定の誤りは生成時に止める)
void validate_body_limits(const HttpServerOptions& options, const std::vector<RouteDef>& routes);

//要求に当てる本文上限。一致した経路の上限、無ければ (表に無い要求も) max_body_bytes
std::size_t body_limit_for(const HttpServerOptions& options, const RouteDef* route);

}
