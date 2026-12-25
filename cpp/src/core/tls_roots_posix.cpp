// Domain: foundation-runtime
//POSIX の OS は、信頼する認証局を全部ファイルで持つ (Windows は tls_roots_win.cpp)
#include "tls_roots.hpp"

namespace portus::detail {

const RootFinder kOsRootFinder = nullptr;

}
