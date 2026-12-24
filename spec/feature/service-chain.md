# サービス間通信の核 (ステートフルプロセスチェーン)

正本の仕様は AIFormat の [`protocol/service-transport.md`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md) と [`protocol/stateful-process-chain.md`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md)。ここには、Portus が持つ範囲と、仕様が実装に任せている点の決め方だけを書く。

## 範囲

入出力を持たない部品だけを置く。TCP と TLS、イベントループとの接続は含まない。Portus のイベントループの上でも、Boost.Asio の上 (Lapilli) でも同じ部品を使えるようにするためである。

| ヘッダ | 中身 |
|---|---|
| `portus/cbor.hpp` | 「CBOR の規則」だけを通す読み書き。`Json` との変換 |
| `portus/service_frame.hpp` | フレームの分割と組み立て、`request` と `error` の body の配置 |
| `portus/chain_unit_id.hpp` | 単位の識別・名前の形 |
| `portus/chain_message.hpp` | 封筒、単位、`ctx`、`ReadChain`、`CancelChain` の型と、`Json` との変換 |

画面との間は、同じ型を JSON の文字列にして運ぶ (`to_json(...).dump()` と `Json::parse`)。

## 仕様が任せている点

- **`length` の上限**は既定 1MiB。`ServiceFrameReader` の引数で変える。範囲の外の `length` と未知の `kind` は、body を待たずに失敗にする。
- **CBOR の上限**は既定で 1MiB・65536 項目・深さ 16。配列と map の要素数は、残りのバイト数を超えていれば、確保する前に拒否する。
- **整数**は ±(2^53 - 1) まで。`Json` の数値が正確に持てる範囲で、画面へ JSON で返す値とも揃う。
- **書き出し**は map のキーを符号化したバイト順に並べる。同じ値はいつも同じバイト列になるので、同じ要求かどうかをハッシュで比べられる。受け取る側では順を問わない。
- **`error` の `message`** は 1024 バイトまでに、文字の切れ目で切る。
- 封筒の読み取りは、`trace` の並び、`call` の外の単位、`status` と `error` / `effect` の組、根の行と `chainState` の一致まで確かめる。
- 読めない理由の文字列には、相手が送った値もキー名も入れない (ログに出してよい)。

`service_auth` と `subject_auth` は借りたバイト列として渡すだけで、写しもログ出力もしない。検証と、検証が済むまで `params` を解釈しないことは呼び出し側が守る。

## 受け入れ条件

- C-1 仕様の「例」の `request` 36 バイトと `error` 25 バイトを、同じバイト列で読み書きする
- C-2 使わない型・不定長・最短でない形・重複したキー・余りのバイトを拒否する
- C-3 フレームの切れ目がどこにあっても、同じフレームを取り出す
- C-4 仕様の例の封筒を読み、書き直すと同じ値になる

復号の入口ごとに fuzz のハーネス (`cpp/fuzz/chain/`) を置く。コーパスは CTest の `fuzz_corpus_*` が全件流す。libFuzzer で回すときは clang で `-DPORTUS_BUILD_FUZZERS=ON -DCMAKE_CXX_FLAGS="-fsanitize=fuzzer-no-link,address,undefined"` を付け、`fuzz_cbor` などを実行する。
