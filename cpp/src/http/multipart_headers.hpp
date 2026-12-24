// Domain: http-server
#pragma once
//multipart/form-data の 1 部分のヘッダ部を読む (src 内部専用)
#include <string>
#include <string_view>

#include "portus/http_multipart.hpp"

namespace portus::detail {

//ヘッダ部から読んだ値。すべて解析に渡したバイト列の中を指す (写さない)
struct MultipartPartHeaders {
	std::string_view name;			//Content-Disposition の name (引用符の中身のまま)
	std::string_view filename;		//同 filename
	std::string_view content_type;	//前後の空白・タブを除いた値
	bool has_filename = false;
	bool has_content_type = false;
};

//block は CRLF で終わる行の並び (区切りの空行は含めない)。undici の formData() と同じ形だけを受ける:
//  Content-Disposition は必須で、値は `form-data; name="..."` に `; filename="..."` が続くか続かないかだけ (大小・空白・順は固定、
//  他の属性・token の値・filename* などの拡張表記・末尾の空白は malformed)。
//  Content-Transfer-Encoding はちょうど "base64" (最後に現れた値) なら malformed、他の値は本文のまま。
//  行内の CR か LF、':' の無い行、token でないヘッダ名も malformed
MultipartStatus parse_part_headers(std::string_view block, MultipartPartHeaders& out);

//name・filename の %0A %0D %22 (大小無視) を LF・CR・'"' に戻す (WHATWG の multipart/form-data の名前の規則)
std::string decode_disposition_value(std::string_view raw);

}
