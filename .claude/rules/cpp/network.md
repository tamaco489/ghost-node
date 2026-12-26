---
paths:
  - "libs/**/*"
---

# C++ のソケットと HTTP の規約

## 対象

- ソケット、イベントループ、HTTP の解析と応答、ルーティング
- 言語の決まりは `.claude/rules/cpp/common.md` も読む

HTTP の解析は `libs/http` に自作する。解析を変えたら、「リクエストの区切り」の入力をテストで確かめる。

## 守ること

### ルーティング

- サーバーが公開するエンドポイントの登録 (`load.add` と `admin.add`) は、`libs/app/src/main.cpp` だけに書く (テスト用の登録は除く)。`just api-check` が、このファイルだけを読んで API の定義と比べるため

### イベントループ

- イベントループのスレッドで、`sleep_for`、条件変数の待ち、同期の DB の API、名前解決を呼ばない。そのスレッドのすべての接続が止まり、注入していない遅延が測定に混ざる
- 注入する遅延は、イベントループのタイマーで待つ。行ロックの中の遅延だけは、トランザクションを開いたままワーカーのスレッドで待つ。ロックを持ち続けないと、競合を再現できないため
- `timerfd` は 0 を設定するとタイマーが止まるので、0 ミリ秒の遅延ではタイマーを使わない
- epoll の 1 回分の処理の途中で閉じた接続は、印を付けて最後に片付ける。同じ回に残った通知が、解放した接続を指すことがある

### 送受信

- `send` には `MSG_NOSIGNAL` を付ける。付けないと、相手が閉じたときに `SIGPIPE` でプロセスが落ちる
- 1 回の `send` と `recv` で、すべて送れる、届くと考えない。残りは続きから処理し、`EAGAIN` では次の通知を待つ
- ソケットは `SOCK_NONBLOCK` と `SOCK_CLOEXEC` を付けて作る

### リクエストの区切り

区切りを読み違えると、残りの本文を次のリクエストとして読み、以後の応答がすべてずれる。

- 次のものは 400 を返し、接続を閉じる
  - 数字以外を含む、または桁があふれる `Content-Length`
  - 値の違う `Content-Length` の重複
  - `Content-Length` と `Transfer-Encoding` の併用
  - ヘッダーの名前とコロンの間の空白、ヘッダーの折り返し
  - `Host` の欠けと重複
- 区切りに関わるエラーを返したあとは、`Connection: close` を付けて必ず接続を閉じる

### 上限

- ヘッダー、本文、送信バッファー、キュー、接続の数に上限を付ける。大きさは、メモリーを確保する前に比べる
- ヘッダーの受信、本文の受信、次のリクエストの待ち、送信に期限を付ける
- 上限の値は、名前の付いた定数か設定にする

### 応答

- 401 には `WWW-Authenticate`、405 には `Allow` を付ける
- `Expect: 100-continue` を無視しない。libcurl は大きな本文を送るときにこれを付け、返事がないと 1 秒待つので、測定に混ざる

### 待ち受けるアドレス

- コンテナの中では `0.0.0.0` で待つ。`127.0.0.1` で待つと、公開したポートからも届かない
- 外に開かない決まりは、Compose の `ports` で守る (`.claude/rules/container/docker.md`)

## 公式ドキュメント

- [RFC 9112](https://www.rfc-editor.org/rfc/rfc9112.html): HTTP/1.1 の解析と、接続の扱い
- [RFC 9110](https://www.rfc-editor.org/rfc/rfc9110.html): ステータスとヘッダーの意味
- [epoll(7)](https://man7.org/linux/man-pages/man7/epoll.7.html): イベントループを変えるとき
- [send(2)](https://man7.org/linux/man-pages/man2/send.2.html): 送信の処理を変えるとき
- [timerfd_create(2)](https://man7.org/linux/man-pages/man2/timerfd_create.2.html): タイマーを使うとき
