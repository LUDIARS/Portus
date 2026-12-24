// Domain: transport-bench
#pragma once
//今の仕様 (TCP + TLS 1.3 の相互認証) の重さを見るために、別の口を TLS で包む
#include <memory>

#include "endpoint.hpp"

namespace bench {

std::unique_ptr<Endpoint> wrap_tls(std::unique_ptr<Endpoint> inner, const Setup& setup);

}
