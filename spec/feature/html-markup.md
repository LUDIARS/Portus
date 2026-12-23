# HTML の組み立て

`portus/markup.hpp`。サーバが画面の HTML を組み立てるサービスのための部品。外から来た値がタグや script になる誤りを、書いた時点で止める。

最初の利用者は Actio。画面を C++ のサーバで組み立てて返す。

## 1. 使い方

```cpp
#include "portus/markup.hpp"
using namespace portus::markup;

Html rows;
for (const auto& item : items)
	rows += html(R"(<li><a href="/items/{}">{}</a></li>)", item.id, item.title);
return portus::html(html(R"(<!doctype html><html lang="ja"><body><ul>{}</ul></body></html>)", rows).str());
```

- `portus::html` (`http.hpp`) は HTML の応答を作る別の関数。`portus` と `portus::markup` の両方を `using` した所では、応答の方を `portus::html` と書く。
- C++20 以降が要る (`consteval`)。ほかの公開ヘッダは C++17 のまま。C++17 で読み込むと `#error` で止まる。

## 2. ひな形

文字列リテラルだけを受ける。コンパイル時に 1 度読み、次のどれかならコンパイルが通らない。

- タグの閉じ忘れ、交差、大文字の名前。32 段を超える入れ子
- 二重引用符の無い属性の値、間に空白の無い属性
- `on` で始まる属性 (`onclick` など)
- 本文の `>` `{` `}`、コメント
- 値の数と型の違い

値 `{}` の扱いは、立つ場所で決まる。

| 場所 | 入る型 | 出し方 |
|---|---|---|
| 本文 | 文字列、数値 | `& < > " '` を文字参照にする |
| 本文 | `Html` | そのまま |
| 属性の値 | 文字列、数値 | 文字参照にする |
| アドレスの属性の全体 `href="{}"` | `Link` | 文字参照にする |
| アドレスの属性の途中 `href="/items/{}"` | 文字列、数値 | `encodeURIComponent` と同じ符号化のあと、文字参照にする。`/` で始まり `//` で始まらないアドレスの続きにだけ書ける |
| タグの中 `<option {}>` | `Flag` | 真のときだけ名前を出す |
| `<script>` と `<style>` の中、`style`・`srcdoc`・`srcset` 属性 | なし | コンパイルの誤り |

アドレスの属性は `href`・`src`・`action`・`formaction`・`poster`・`cite`・`data-src`。

## 3. 型

- `Html`: でき上がった HTML。`html()` だけが作れ、文字列からは作れない。`+=` でつなぐ。
- `Link`: アドレスの全体。`/` で始まる同じサイトの中か、`http://`・`https://` だけを通す。`javascript:`、`data:`、`//host`、`/\host`、空白か制御文字を含むものは `#` にする。例外は投げない。
- `Flag`: 値の無い属性。`selected`・`checked`・`disabled`・`hidden`・`open` を用意してある。ほかは `inline constexpr Flag required{ "required" };` のように足す。

## 4. しないこと

- 文字列をそのまま HTML として入れる口は作らない。既にある HTML を無害にする処理も持たない。
- 値の文字の正しさ (UTF-8) は見ない。外から来たバイト列は、先に `utf8_decode_lossy` などで直す。
- ひな形のファイルを実行時に読む形、繰り返しや条件の記法は持たない。C++ で書く。
- 長さの上限は持たない。値の長さは呼び出し側で決める。
- `<textarea>` の直後の改行はブラウザが 1 つ捨てる。値の先頭の改行を残すには、ひな形に改行を 1 つ書く。

## 5. 検証

`cpp/tests/markup_test.cpp`。ひな形の誤りは `static_assert` で確かめる。C++20 以降が要るので、C++23 の `portus_tests_cxx23` に置く。
