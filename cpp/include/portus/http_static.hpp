// Domain: http-server
#pragma once
//配布物の静的配信。返すファイルを起動時に列挙して固定し、ファイルごとに GET と HEAD のルートを作る (表に無いものは 404 のまま)。
//  ハンドラは要求ごとにディスクを同期で調べて読む (ブロックする)。HttpServerOptions::worker_threads を 1 以上にした構成で使う
//  (0 にするとイベントループの上で読み、読み終わるまで他の接続が止まる)
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "portus/http.hpp"

namespace portus {

//返してよいファイル 1 つ
struct StaticFile {
	//root からの相対パス。'/' 区切りで、各区切りは [A-Za-z0-9._-] だけ ("." ".."、'.' で始まる・終わる区切りは不可)
	std::string path;
	//この応答に足すヘッダ (Cache-Control: no-store など)。content-type・last-modified・content-range・accept-ranges と、
	//  サーバが付ける content-length・connection・transfer-encoding・x-request-id は指定できない
	HeaderList headers;
};

struct StaticFilesOptions {
	std::filesystem::path root;						//起動時に正規化する (root 自体はリンク経由でもよい)
	std::vector<StaticFile> files;					//返してよいファイルの全部
	//必須 (既定なし。0 のままなら起動時に std::invalid_argument)。これを超えるファイルは返さない。
	//  1 要求でファイル全体を読み (HEAD・Range も)、応答は送信待ちに写るので、最悪は max_connections × max_file_bytes を抱える。
	//  配る中で最大のファイルに合わせて決める
	std::size_t max_file_bytes = 0;
	bool index_at_root = false;						//"/" でも index_file を返す
	std::string index_file = "index.html";			//index_at_root のとき files に載っていること
	Json meta = Json::object();						//作るルートの meta (ミドルウェアが見る公開の印など)
};

//@hono/node-server の serveStatic と同じ Content-Type。Aedilis が配る拡張子 (html js css map svg ico png webmanifest json txt) だけを持つ。
//  拡張子は大小無視。表に無い拡張子・拡張子なしは nullopt
std::optional<std::string> static_content_type(std::string_view path);

//1 ファイルを返すハンドラ。パス変数付きの独自ルートから使う (例: UUID を確かめてから meetings.html を返す)。
//  起動時の検査: path の規則、root の下にあること、途中と本体がシンボリックリンク・リパースポイントでないこと、通常ファイル、
//  max_file_bytes 以下、表にある拡張子、追加ヘッダの名前と値。違反は std::invalid_argument
//  要求ごとに同じ検査をしてから上限付きで読む (起動後に消えた・リンクに替わった・上限を超えたファイルは 404)。
//  GET は単一の Range (206 / 416) を受ける。HEAD は Range を見ずに 200 を返す (本文はサーバが省く)。
//  HEAD と Range もファイル全体を読む (長さを本文から決めるため)。ディスクを同期で読むので worker_threads > 0 の構成で使う
Handler static_file_handler(const StaticFilesOptions& options, const StaticFile& file);

//files のそれぞれに "/<path>" の GET と HEAD、index_at_root なら "/" の GET と HEAD を作る。
//  path の重複・index_file が files に無いことも std::invalid_argument
std::vector<RouteDef> static_file_routes(const StaticFilesOptions& options);

}
