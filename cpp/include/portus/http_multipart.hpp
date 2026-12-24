// Domain: http-server
#pragma once
//multipart/form-data の本文を解析する。部分の数・ヘッダ部・値の長さに上限を置き、ファイルは本文の中の範囲で返す (写さない)
#include <cstddef>
#include <map>
#include <string>
#include <string_view>

#include <lorica/input_budget.hpp>

namespace portus {

struct MultipartLimits {
	std::size_t max_body_bytes = 1024 * 1024;		//本文全体
	std::size_t max_parts = 16;						//部分の数 (閉じの区切りまで)
	std::size_t max_part_header_bytes = 8 * 1024;	//1 部分のヘッダ部 (空行まで)
	std::size_t max_field_bytes = 64 * 1024;		//文字欄 1 つの値
	std::size_t max_file_bytes = 1024 * 1024;		//ファイル 1 つの長さ
};

//filename 付きの部分。中身は解析に渡した本文の [offset, offset + length)。本文より長く使わない
struct MultipartFile {
	std::string name;
	std::string filename;
	//File.type と同じ正規化: 部分に Content-Type が無ければ "text/plain"、U+0020〜U+007E 以外を含めば ""、他は小文字にした値
	std::string content_type;
	std::size_t offset = 0;
	std::size_t length = 0;
};

//Hono の parseBody と同じく、同じ名前は種類をまたいで後勝ち。1 つの名前は fields と files のどちらか一方にだけ在る
//  名前・値・filename は本文のバイト列のまま (UTF-8 としての検査・置換はしない)。名前と filename の %0A %0D %22 は改行と '"' に戻す
struct MultipartForm {
	std::map<std::string, std::string> fields;		//名前 → 最後の文字欄の値
	std::map<std::string, MultipartFile> files;		//名前 → 最後のファイル
};

enum class MultipartStatus {
	ok,
	not_multipart,		//Content-Type が multipart/form-data でない (解析できない場合も含む)
	invalid_boundary,	//boundary が無い・空・70 バイト超・RFC 2046 で使えない文字を含む
	malformed,			//区切り・部分のヘッダ・Content-Disposition が undici の受ける形でない (前置き・後置きを含む)、または base64 の符号化
	too_many_parts,		//max_parts を超えた
	header_too_large,	//部分のヘッダ部が max_part_header_bytes を超えた
	field_too_large,	//文字欄の値が max_field_bytes を超えた
	file_too_large,		//ファイルが max_file_bytes を超えた
	body_too_large,		//本文が max_body_bytes を超えた
	budget_exhausted,	//input_budget が足りない (確保の前に計上する)
};

struct MultipartResult {
	MultipartStatus status = MultipartStatus::ok;
	MultipartForm form;	//status が ok のときだけ中身を持つ
	bool ok() const { return status == MultipartStatus::ok; }
};

//content_type は要求の Content-Type ヘッダの値。budget には 1 部分ごとに、写す文字列のバイト数・要素 1・確保回数を確保の前に計上する
//  失敗したときの form は空。予算は計上済みの分だけ減ったまま (返金しない)
MultipartResult parse_multipart_form_data(std::string_view content_type, std::string_view body,
	const MultipartLimits& limits, lorica::input_budget& budget);

}
