# 両端が証明書を示し合う TLS

サービス間の接続に使う、TLS 1.3 の相互認証。決まりの正本は AIFormat の [`protocol/service-transport.md`](https://github.com/LUDIARS/AIFormat/blob/main/protocol/service-transport.md)「経路の保護」。HTTPS と wss の TLS (`portus/tls.hpp`、`portus/ws.hpp`) は変えない。

## 口

- `portus/tls_mutual.hpp`: `TlsMutualContext::create` が、自分の証明書と鍵、ALPN、相手を確かめる関数 (`verify_peer`) から設定を作る。`tls_key_sha256` は、登録に使う公開鍵の指紋を証明書から、`tls_public_key_sha256` は公開鍵だけの PEM から読む。`tls_self_signed` は、Ed25519 の秘密鍵から自分の証明書を作る。
- `TcpConn::enable_tls_mutual` で接続を包む。ハンドシェイクが終わると `set_on_secure` の関数が呼ばれ、`tls_peer()` で相手の名前と公開鍵の指紋が分かる。

## 決まり

- TLS 1.3 だけを使う。セッションの再開と early data は使わない。
- 相手が証明書を示すこと、証明書の有効期間、ALPN の一致は必ず確かめる。外す設定は無い。
- 相手を受け入れるかどうかは `verify_peer` が決める。登録した鍵と照合する方式でも、ほかの方式でも差し替えられるように、公開鍵の指紋と証明書の DER を渡す。発行者の署名は確かめていないので、証明書に書かれた名前だけで判断しない。
- `verify_peer` はイベントループの上で呼ぶ。待つ処理をしない。例外と空の名前は拒否になる。
- 相手が示す証明書は合計 32KiB まで。
- 秘密鍵の値は、失敗の理由にもログにも出さない。合言葉つきの鍵は読まない (端末へ聞きに行かない)。

client のハンドシェイクは、server が client の証明書を確かめる前に終わる (TLS 1.3 の順番による)。断られた client は、`set_on_secure` の後に閉じ、`tls_failure()` に理由が入る。

## 受け入れ条件

- T-1 両端が登録し合った鍵でだけつながり、互いの名前が分かる
- T-2 登録していない鍵、証明書なし、有効期間の外、TLS 1.2、ALPN の不一致 (示さない場合を含む) では、中身が一つも届かずに閉じる
- T-3 ハンドシェイクの前に書いた分は、相手を確かめてから送る
- T-4 HTTPS と wss の動きが変わらない (`tls_test`)
