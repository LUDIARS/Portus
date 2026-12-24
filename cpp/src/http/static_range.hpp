// Domain: http-server
#pragma once
//静的配信の Range ヘッダの解釈 (src 内部専用)。@hono/node-server 2.1 の serveStatic と同じ規則
#include <cstddef>
#include <optional>
#include <string_view>

namespace portus::detail {

//両端を含む範囲
struct ByteRange {
	std::size_t first;
	std::size_t last;
};

//header は空でない Range の値。/^(?:bytes=)?(?!-$)(\d*)-(\d*)$/ に合わなければ (複数範囲・単位違いなど) "0-" として扱う。
//  "a-b" は b を末尾で切り詰め、"a-" は末尾まで、"-n" は末尾 n バイト。
//  size が 0、"-0"、a が size 以上、a > b なら nullopt (416)。数字は大きすぎても飽和させて比べる
std::optional<ByteRange> resolve_byte_range(std::string_view header, std::size_t size);

}
