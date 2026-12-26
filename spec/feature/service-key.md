# サービスの鍵を作る道具

`portus-service-key` は、サービス間の接続に使う Ed25519 の鍵を 1 つ作る。秘密鍵は指定したファイルに置き、画面には公開鍵と指紋だけを出す。
OpenSSL の入っていない PC でも、この実行ファイル 1 つで動く。

## 使い方

```
portus-service-key <秘密鍵を置くファイル>
```

1. サービスを動かす PC で、サービスを動かす利用者として実行する。鍵は、サービスごと、PC ごとに作る。
2. 出てきた公開鍵を、Cernere に登録する。返る指紋が、画面の指紋と同じかを見る。
3. 秘密鍵は、そのサービスの秘匿の置き場に入れる。ほかの PC に写さない。

| 終わりの値 | 意味 |
|---|---|
| 0 | 鍵を置いた |
| 1 | 鍵を作らなかった。理由は標準エラーに出る |
| 2 | 使い方が違う |

## 決まり

- 秘密鍵は PKCS#8 の PEM (`BEGIN PRIVATE KEY`)、公開鍵は SPKI の PEM (`BEGIN PUBLIC KEY`)。指紋は `tls_public_key_sha256` と同じ値。
- 読み書きできるのは、実行した利用者だけ。Linux は `0600`、Windows はその利用者の 1 行だけの許可で、フォルダの許可を引き継がない。持ち主も、管理者の組ではなくその利用者にする。
- 許可はファイルを作るときに付け、秘密鍵を書く前に読み戻して確かめる。許可を持てない場所 (FAT の USB メモリなど) には置かない。
- もう何かある所には置かない。行き先の無いリンクも同じ。入れ替えるときは、別の名前で新しく作る。
- フォルダは作らない。打ち間違えた場所に鍵を残さないため。
- 途中で失敗したら、作りかけのファイルを消す。
- 秘密鍵は、画面にも、失敗の理由にも出さない。
- PC の管理者は、許可を書き換えて読める。それは防がない。

## 1 つの実行ファイルにする

OpenSSL と C++ の実行時を中に入れて作る。CI の `service-key` がこの形で作り、Windows では Windows 自身の DLL しか要らないことを確かめて、成果物 `portus-service-key-windows`、`portus-service-key-linux` に残す。

```
cmake -S cpp -B build -DCMAKE_BUILD_TYPE=Release -DOPENSSL_USE_STATIC_LIBS=TRUE -DPORTUS_BUILD_TESTS=OFF -DPORTUS_WITH_POSTGRES=OFF <下の 1 行>
cmake --build build --config Release --target portus_service_key_command
```

- Windows: `-DOPENSSL_MSVC_STATIC_RT=TRUE -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`
- Linux: `-DCMAKE_EXE_LINKER_FLAGS=-static`

## 受け入れ条件

- SK-1 置いた秘密鍵から `tls_self_signed` で作った証明書の指紋が、画面の指紋と同じになる
- SK-2 誰でも読めるフォルダに置いても、ほかの利用者は読めない (Windows と Linux で、本物の別の利用者で確かめる)
- SK-3 もう何かある所と、行き先の無いリンクには置かず、中身も変えない
- SK-4 許可を持てない場所では断り、何も残さない
- SK-5 Windows で、Windows 自身の DLL のほかに何も要らない
