# サービス間通信の核 (ステートフルプロセスチェーン)

正本の仕様は AIFormat の [`protocol/service-transport.md`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md) と [`protocol/stateful-process-chain.md`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/stateful-process-chain.md)。ここには、Portus が持つ範囲と、仕様が実装に任せている点の決め方だけを書く。

## 範囲

入出力を持たない部品だけを置く。サービス間の接続 (共有メモリと wss) は Celeritas が、この部品を使って持つ。

| ヘッダ | 中身 |
|---|---|
| `portus/cbor.hpp` | 「CBOR の規則」だけを通す読み書き。`Json` との変換 |
| `portus/service_frame.hpp` | wire v4 フレーム (`var15` 長・16 bit ID・`END_STREAM`・`GOAWAY`・`CRC-8/AUTOSAR`・`CRC-32C`) の分割・再構築、`request` と `error` の body の配置 |
| `portus/chain_unit_id.hpp` | 単位の識別・名前の形 |
| `portus/chain_message.hpp` | 封筒、単位、`ctx`、`ReadChain`、`CancelChain` の型と、`Json` との変換 |
| `portus/chain_tree.hpp` | 呼ばれた側が持つ木 1 つ。単位の追加と開始、終わり方の伝わり、取消・期限・失効、相手の行の写し |
| `portus/chain_host.hpp` | 呼ばれた側の受付台帳。同じ要求の識別、規定時間での応答、push、`ReadChain`、`CancelChain`、保持、`durable` の記録 |
| `portus/chain_envelope_split.hpp` | 封筒を、フレームに収まる大きさに分ける |
| `portus/chain_json.hpp` | 画面 (HTTPS と WebSocket) と、一回の仕事で終わる子プロセスへ JSON で運ぶ形 |
| `portus/chain_call.hpp` | 呼ぶ側。封筒の重ね合わせ、確かめる時刻、`requestId` をいつ使い終わるか |

正本は、画面と子プロセスについては [`protocol/chain-carriage.md`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/chain-carriage.md)。

## 仕様が任せている点

- **物理フレーム上限**は 32,767 B (`L <= 32,765`)、**論理メッセージ body 上限**は 1,048,571 B (1 MiB − 5 B)。片方の端だけが違う値を持つと正しい相手を切るので、再構築の上限 (同時 8 件、8 MiB、最小の fragment 512 B、2,048 枚、10 秒) と合わせて版の定数とし、設定では変えられない。非正規 `var15`・範囲外の `length`・未知の `kind`・予約 bit 非 0・`END_STREAM` 違反は body を待たずに失敗にし、末尾の `CRC-8/AUTOSAR` 不一致とチャンク再構築違反 (同一 `(dirBit, firstId)` への割込・微小非最終チャンク・1 チャンク完結・重複/サイクル・上限超過・期限切れ) も失敗にする。
- **再構築の期限**は、再構築ごとに、最後のチャンクから数える。全体の時間には期限が無い。届かなくなったことは `check_timeouts` を呼ばないと分からないので、接続部は `active_count` が 0 でない間、数秒おきに呼ぶ。
- **`frameBudget`** は 522 B 以上とする。それより小さいと、分割した fragment が 512 B を割って相手に切られるので、`encode_service_message` が送る前に断る。
- **CBOR の上限**は既定で 1MiB・65536 項目・深さ 16。配列と map の要素数は、残りのバイト数を超えていれば、確保する前に拒否する。
- **整数**は ±(2^53 - 1) まで。`Json` の数値が正確に持てる範囲で、画面へ JSON で返す値とも揃う。
- **書き出し**は map のキーを符号化したバイト順に並べる。同じ値はいつも同じバイト列になるので、同じ要求かどうかをハッシュで比べられる。受け取る側では順を問わない。
- **`error` の `message`** は 1024 バイトまでに、文字の切れ目で切る。
- 封筒の読み取りは、`trace` の並び、`call` の外の単位、`status` と `error` / `effect` の組、根の行と `chainState` の一致まで確かめる。
- 読めない理由の文字列には、相手が送った値もキー名も入れない (ログに出してよい)。

## 使い方

どの部品も時刻を引数で受け、排他を持たない。イベントループか strand 1 つから使う。

呼ばれた側は、フレーム・版・資格情報・CBOR・`ctx`・権限の順に確かめてから `ChainHost::accept` を呼ぶ。

1. `started` なら `tree(key)` で木を受け取り、根を `start` し、単位を `add` する。`existing` と `refused` では実行しない。
2. `take_ready` が返した単位を、サービスが決めた並列の数まで `start` して動かす。終わったら `set_result`、`finish`、`fail` を呼ぶ。後ろの単位の開始や親の終端は木が決める。
3. 木を進めるたびに `flush` を、`next_due` の時刻に `poll` を呼ぶ。`ChainHostOutput` の `frames` を順に送り、`released` の `requestId` を使い終わりとし、`check` にあるチェーンの `take_stops` を見て作業を止める。
4. 接続の送信待ちが溜まったら `set_writable(接続, false)`、切れたら `drop_connection` を呼ぶ。

根の結果は `set_data` で入れる。根は、`finish` と `set_data` の両方が済み、子がすべて終わると終端になる。

ほかのサービスを呼ぶ単位は、`req` と `call_unit_limit` を付けて足し、`child_context` の `ctx` で呼ぶ。相手の封筒は `observe` に渡す。相手の行のうち何を見せるかは `filter` で必ず選ぶ (状態だけなら `keep_chain_outline`)。

呼ぶ側は、チェーンごとに `ChainCall`、接続ごとに `ChainInbox` を持つ。`ChainInbox::on_disconnect` が返したチェーンと、`check_due` を過ぎたチェーンに `ReadChain` を送る (番号は `open_read` で取る)。`ReadChain` が error で返っても、元の仕事が断られたとは限らない (`Received::read`)。`refuse` で単位を終えず、結果は不明として扱う。

1 本の接続の両端が呼び合うときは、どちらの端も `ChainHost` と `ChainInbox` を 1 つずつ持ち、届いたフレームを `service_frame_side` で振り分ける。`requestId` は要求を出した側ごとの番号なので、両端で同じ値になってよい。呼ばれた側が、同じチェーンの続きとして同じ接続で呼び返してもよい。チェーンでない答え (`CancelChain` など) は、`ChainInbox::waits_for` で解析の前に見分ける。

## 画面と子プロセスでの使い方

どちらも `ChainDestination::encoding` を `json` にし、`ChainHostOptions::max_body_bytes` を `kChainJsonMaxEnvelopeBytes` 以下にする。認証と `Origin` の確認は、読む前に呼び出し側が行う。

- **HTTPS**: 始める要求は `parse_chain_start`、続きの読み取りと取消は `parse_chain_http_read` と `parse_chain_http_cancel` で読む。`ChainDestination::answer_only` を立てて渡すので、答えるだけで push の届け先にならない。答えは `chain_http_answer`、断るときは `chain_http_refusal` で作る。
- **WebSocket**: `parse_chain_screen_message` の結果が `other` なら、相乗りしているほかの用途へ渡す。`broken` なら接続を切る。`refused` には `chain_screen_error` で答える。`ReadChain` の届け先には、メッセージの `requestId` を入れる。応答か push を待っている番号と重なったら、接続を切る (使い終わりは `ChainHostOutput::released`)。
- **子プロセス**: `ChainLineReader` で行に分け、最初の一行を `parse_chain_start`、後の行を `parse_chain_line_cancel` で読む。`ChainHostOutput::frames` を `chain_line` で書く。標準出力をテキストで開いていて改行が CRLF になっても、読む側は受ける。
- **起動する側**: `chain_line_start` を書き、届いた行を `parse_chain_line` で読んで `ChainCall::apply` に渡す。終端の封筒の前に子プロセスが終わったら、終了コードによらず、呼び出しの単位を `failed` (`interrupted`、`effect` は `unknown`) にする。

JSON は CBOR と同じ範囲だけを受ける。二度出る key は、エスケープで書かれていても拒否する。

## 木と台帳の、仕様が任せている点

- 取消で止めた単位か始めなかった単位があれば、根の自分の分が後から失敗しても、根は `cancelled` にする。その下の単位の失敗は、その行に残る。
- 呼び出しの単位を、呼ぶ側が先に終わらせたとき (`fail`、`refuse`、`confirm_cancelled`) も、相手の残りの行を次と同じように閉じる。
- 失敗した親の `effect` は、子と自分の `effect` をまとめる。同じなら同じ値、`unknown` があれば `unknown`、混ざれば `partial`。`effect` を書かずに成功した単位は、`read_only` の操作なら `none`、そうでなければ `unknown` と数える。
- 自分の分が失敗した親は、まだ始めていない子を `skipped` にする。動いている子は待つ。
- 値 1 つの大きさを body の上限の 1/4・約 16000 項目・入れ子 12 までにし、行 1 つと `data` が必ず 1 つのフレームに収まり、受け手の既定の上限で読めるようにする。JSON で運ぶときは、エスケープで長くなった行が 1 つだけで上限を超えることがある。
- 開始や追加だけの変化は 200ms まとめて送る。
- 保持している結果の合計が上限を超えたら、`retainMs` を守るために古いものを捨てず、新しい受付を `CHAIN_BUSY` で断る。
- 失効の前に終わっていて、まだ答えていなかった要求には、`CHAIN_UNAUTHENTICATED` を返す。`pending` で答えた後なら何も送らないので、呼ぶ側は待つ時刻を過ぎてから、認証し直して `ReadChain` で読む。
- 相手が根の行だけで終わりを知らせたとき、相手の残りの行は、同じ `kind` の `failed` (`effect` は `unknown`) か `skipped` にする。
- `durable` なチェーンでは、`save` に出たら `record` を保存して `saved` を呼ぶ。応答と push には、保存した所までを送る。保存の間に木が進んでもよい。再起動の後は `restore` で戻し、途中だったものは `interrupted` で終える。
- 再起動をはさんで続く仕事は、`restore` に `resume` を渡して続ける。動いていた単位は動いたまま戻るので、続ける側が `finish` か `fail` で終える。利用者のいるチェーンは、`resume` でも `interrupted` で終える。再起動で Cernere とのセッションが切れ、利用者の証明も失効しているためである。封筒から分からないことに左右される木 (ほかのサービスを呼んでいる途中、成功していない単位がもうある) と、取消の後、期限の後、`status_only` も、同じく終える。続ける木には単位を足せないので、要る単位は再起動の前に足しておく。期限は元の要求のまま進む。続けた後は、どの単位も必須 (`required`) として扱う。
- 封筒に出ない途中の事 (木の `cancel` を直に呼んだこと、子を待っている単位に呼んだ `finish` と `fail`、最後の保存より後の変化) は、`resume` では戻らない。続ける側が、どこまで済んだかを自分の記録で確かめられる操作だけに使う。
- 再起動の後にも単位を足す仕事や、必須でない単位がある仕事は、`resume` では足りない。`rebuild` に、自分の記録から木を組み立て直す関数を渡す。組み立てた木を保存した姿と比べ、同じ行は前の番号のまま、変わった行と新しい行は続きの番号にするので、呼んだ側は `ReadChain` で続きだけを受け取る。止まっている間に終わっていれば、終わりまで組み立ててよい。足せる単位は、宣言の `required_units` までか、保存した数までである (要求の `unitLimit` は記録に無く、この 2 つはその内だと分かっている)。`resume` が続けない、利用者のいるもの、取消の後、期限の後、`status_only` と、組み立てた木が保存した姿の続きにならないもの (単位が足りない、終わっていた単位の終わり方が違う) は断る。断られたら `restore` で終える。
- `durable` と一緒に `status_only` を立てた操作 (仕様の `status-only`) では、`record` は値と `key` を含まない。動いている間は、値をメモリから答える。`error` の種類は決まった名前なので残す。再起動の後は、終わっていれば `CHAIN_GONE`、途中だったものは、`interrupted` を保存し終えてから根の行だけで答える。

`service_auth` と `subject_auth` は借りたバイト列として渡すだけで、写しもログ出力もしない。検証と、検証が済むまで `params` を解釈しないことは呼び出し側が守る。

呼ぶ側の `ChainInbox` は、番号を 1〜65535 で巡回させ、次のどれかになるまで使い回さない。

- 終端の応答か push、または `error` を受け切った。
- 同じ接続の後の要求へ届け先が移り、両方の応答を受け切り、元の番号の再構築も残っていない。再構築の途中かは、`ServiceFrameReassembler::assembling` をつないで聞く。
- 待つのをやめた (`give_up`) 番号は、届いた物を捨て、終端が届いてから放す。

出していないか、終わった番号に何か届いたら、接続を切る。呼ばれた側は `ChainHostOutput::frames` を書いてある順に 1 つずつ送り切り、`end_stream` をフレームの `END_STREAM` に入れる。

同時に分割中の件数を 8 件までに保つことと、`goaway` を返し合って両方向が終わってから閉じることは、送信の列と両方向の要求を持つ接続部 (Celeritas) が受け持つ。

## 受け入れ条件

- C-1 仕様の「例」の `request` 32 バイトと `error` 21 バイト (CRC-8/AUTOSAR) を、同じバイト列で読み書きする
- C-2 使わない型・不定長・最短でない形・重複したキー・余りのバイトを拒否する
- C-3 フレームの切れ目がどこにあっても、同じフレームを取り出す
- C-4 仕様の例の封筒を読み、書き直すと同じ値になる
- C-5 仕様の「受け入れケース」のうち、入出力と認証によらないものを満たす (`chain_tree_test`、`chain_host_test`、`chain_call_test`)
- C-6 無作為な進行・切断・送信待ち・分割・取消・期限の後、呼ぶ側と呼ばれた側の木が一致する (`chain_random_test`)
- C-7 1 本の接続の両端が、同じ番号で呼び合い、同じチェーンの中で呼び返しても混ざらない (`chain_duplex_test`)
- C-8 `status_only` の操作の記録に、`result`・`data`・`req.input`・`key` の中身が入らず、再起動の後も同じ要求を実行しない (`chain_status_only_test`)
- C-9 画面が HTTPS で始めて WebSocket で続きを受け、子プロセスが一行ずつ書いた封筒を起動した側が重ねる。CBOR で運べない値、知らない `chain.` の種別、上限を超える行を拒否する (`chain_json_test`)
- C-10 再起動をはさんで続けたチェーンが、続きの番号で終わりまで届き、続けられないものと利用者のいるものは `interrupted` で終わる (`chain_tree_test`、`chain_host_test`)
- C-11 再起動の後に作り直した木が、保存した姿の続きの番号になり、呼んだ側が矛盾なく終わりまで受け取る。食い違う木は断る (`chain_tree_test`、`chain_host_test`)
- C-12 遅い回線で 10 秒を超えて届く最大の body を受け取り、チャンクが 10 秒を超えて途切れた再構築では切る。最大の body を 8 件混ぜて受け取り、9 件目の分割で切る (`service_frame_test`)
- C-13 届け先を移しながら少ない番号を使い回しても、分割した前の push が、使い直した番号のチェーンへ届かない (`chain_wire_test`)

復号の入口ごとに fuzz のハーネス (`cpp/fuzz/chain/`) を置く。コーパスは CTest の `fuzz_corpus_*` が全件流す。libFuzzer で回すときは clang で `-DPORTUS_BUILD_FUZZERS=ON -DCMAKE_CXX_FLAGS="-fsanitize=fuzzer-no-link,address,undefined"` を付け、`fuzz_cbor` などを実行する。
