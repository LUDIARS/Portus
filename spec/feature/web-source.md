# 外のページを読む部品 (`portus::web`)

## 目的

外のページやフィードを取りに行き、文字にして読むサービスが共に使う部品。Node から移した結果が変わらないように、
JavaScript と同じ結果を返す。Memoria の C++ 版で作ったものを移し、Tendentia の C++ 版からも使う。

## 構成

任意ターゲット `portus::web` (`PORTUS_BUILD_WEB`)。Portus だけをビルドするときは作り、取り込む側では既定で作らない。`portus` 本体は依存しない。

| 場所 (`include/portus/web/`) | 中身 |
|---|---|
| `net/public_fetch.hpp` | 公開の http(s) の URL を取る。名前を引くのは 1 度だけで、公開でないアドレスが 1 つでも混ざれば断り、調べたアドレスへつなぐ。転送は 5 回まで、そのたびに調べ直す。大きさと時間に上限がある |
| `net/url.hpp`・`web_url.hpp`・`host_name.hpp` | `new URL` と同じ URL の読み方。日本語のホスト名は ASCII の名前にする |
| `net/interfaces.hpp` | この端末の動いているインターフェースとアドレス |
| `charset/decode.hpp` | `TextDecoder` と同じ文字コードの変換 (日本語の 3 つ、Unicode、1 バイトのもの) |
| `xml/loose_parser.hpp` | fast-xml-parser 4.5 と同じ木になる、少し崩れた XML の読み取り |
| `text/` | `normalize('NFKC')`、`toLowerCase`、`slice`、`String(x)`、`Number(x)`、zod 4 と同じ文の形の確かめ |

## 制約

- 取得は完了まで戻らない。ワーカースレッドから使い、イベントループのスレッドからは呼ばない。
- `net/url.hpp` は Lapilli native の `lapilli::url` と同じ決まり。直すときは両方を直す。
- 文字の表は `node cpp/tools/web/generate_tables.mjs` で作る。手で直さない。

## 確かめ方

`portus_web_tests`。期待値は Node (TextDecoder、fast-xml-parser、zod、`new URL`) が実際に返したもの。外へはつながない。
