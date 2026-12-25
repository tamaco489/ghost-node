---
paths:
  - "libs/**/*"
  - "db/schema/**/*"
---

# C++ から PostgreSQL を使うときの規約

## 対象

- サーバーが実行する SQL、トランザクション、接続の扱いと、時刻の渡し方
- 言語の決まりは `.claude/rules/cpp/common.md`、テーブルの定義は `.claude/rules/db/schema.md` も読む

接続のライブラリは libpq。直接使うのは `libs/db` の中だけにし、ほかのモジュールは `ghost::db` の `Connection` と `Transaction` を使う。

## 守ること

### SQL

- 値は必ずパラメーターで渡す。文字列の連結や `std::format` で SQL を組み立てない
- 表と列の名前に、外から来た値を使わない
- SQL とテーブルの定義に、業務の時刻として `now()`、`CURRENT_TIMESTAMP`、`DEFAULT now()` を書かない。時刻はサーバーから渡す
- date の列は、`sim::japan_date` で決めた日付を、1970-01-01 からの日数の `std::int32_t` で読み書きする。date に足せるのは integer だけで、`std::int64_t` は bigint になり失敗する。`libs/db` は date を扱わず、timestamptz を SQL で date に変えると、接続のタイムゾーンで日付がずれるため
  - 読むとき: `SELECT <列> - DATE '1970-01-01'`
  - 書くとき: `SET <列> = DATE '1970-01-01' + $2`

### トランザクションとロック

- 更新の判断は、`FOR UPDATE` でロックを取ってから読んだ値で行う。ロックの前に読んだ値は古いことがある
- 複数の行のロックは、決めた順 (テーブルの順、主キーの順) で取る。順が違うとデッドロックになる
- トランザクションを開いたまま、注入する遅延や外部の応答を待たない。待つことが仕様のときは、理由をコメントに書く

### 失敗

- エラーは SQLSTATE で分ける。文章で分けない
- libpq とサーバーのエラーの文章を、例外に入れない。主文にも、変換できなかった引数の値が入る
- 再試行するなら、`40001` と `40P01` だけを、トランザクションの最初からやり直す。回数に上限を付け、メトリクスで数える。隠れた再試行は、レイテンシを説明できなくする
- `COMMIT` の結果が分からないときは、再試行しない

### 認証の要る API

- `auth::on_authenticated_worker` か `auth::on_authenticated_precheck` で作る。400 の検査は `validate` に書く。`work` に書くと、DB の障害が先に掛かり、400 になるはずのリクエストが 500 になる。`on_authenticated_worker` では、DB を使わずマスターだけで決まる 404 も、同じ理由で `validate` で返す
- `on_authenticated_precheck` は DB の障害を引かない。続きの処理で `take_database_fault()` を 1 回だけ呼ぶ。忘れてもビルドは通るので、`fail_next` で失敗するテストを書く

### 接続

- `statement_timeout`、`lock_timeout`、`idle_in_transaction_session_timeout` を設定する。どれも既定では無効
- 接続を待つ時間と、接続の数に上限を付ける
- 1 つの接続を、複数のスレッドから同時に使わない

## 公式ドキュメント

使っているバージョン (PostgreSQL 18) のページを読む。

- [libpq](https://www.postgresql.org/docs/18/libpq.html): `libs/db` を直すとき
- [明示的なロック](https://www.postgresql.org/docs/18/explicit-locking.html): ロックを取る処理を書くとき
- [トランザクションの分離](https://www.postgresql.org/docs/18/transaction-iso.html): 読んだ値で更新するとき
- [直列化の失敗の扱い](https://www.postgresql.org/docs/18/mvcc-serialization-failure-handling.html): 再試行を書くとき
- [クライアントの接続の既定値](https://www.postgresql.org/docs/18/runtime-config-client.html): タイムアウトを設定するとき
- [エラーコード](https://www.postgresql.org/docs/18/errcodes-appendix.html): 失敗を分けるとき
