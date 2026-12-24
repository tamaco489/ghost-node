---
paths:
  - "db/schema/**/*"
---

# テーブルの定義の規約

## 対象

- `db/schema/` の、表、制約、索引の定義
- 時刻の渡し方は `.claude/rules/cpp/postgresql.md`、定義の流し方は `.claude/rules/db/load.md` も読む

## 特性

- マイグレーションは使わない。投入のたびに `DROP` と `CREATE` で作り直すので、定義のファイルをそのまま書き換える
- 外部キーを張る範囲、番号の振り方、`CHECK` をどこまで書くかは決まっていない。勝手に決めず、ユーザーに確かめる

## 守ること

### 作り直し

- `DROP TABLE IF EXISTS` を先に書き、参照する側の表から消す
- `DROP TABLE` に `CASCADE` を付けない。ほかの表の外部キーまで、エラーにならずに消える

### 列

- 日時は `timestamptz` にする。`timestamp` は、値に付いたオフセットを、エラーにせずに捨てる
- 必ず値が入る列は `NOT NULL` にする。`NULL` を許す列は、`NULL` が何を表すかを `COMMENT ON` に書く
- `CHECK` は `NULL` を通し、`UNIQUE` は `NULL` どうしを重複とみなさない。防ぎたいときは `NOT NULL` も付ける
- 残高のように正確さが要る数に、`real` と `double precision` を使わない。整数か `numeric` にする
- 文字列は `text` にする。`char(n)` は、足りない分を空白で埋める
- 更新の日時を入れるトリガーを作らない。DB の時計が使われ、サーバーから渡した時刻と食い違う
- 表と列に、日本語の `COMMENT ON` を付ける

### 鍵と索引

- 外部キーには、`ON DELETE` の動きを書く
- 外部キーの参照する側の列に、索引を付ける。自動では作られず、参照先を消すたびに表の全体を読む
- `PRIMARY KEY` と `UNIQUE` の列に、索引を重ねて作らない。自動で作られる
- 索引は、使うクエリがあるものだけを足し、名前は `idx_<表>_<列>` にする。書き込みのたびに更新され、遅くなる
- `IDENTITY` の列に番号を指定して投入したら、`setval` で続きの番号に進める。進めないと、次の追加が主キーの重複で失敗する

## 検証

リポジトリのルートで、使い捨てのコンテナを使って実行する。手元で動いている DB では試さない。

```sh
C=ghost-node-schema-check
docker run -d --rm --name "$C" -e POSTGRES_PASSWORD=check -v "$PWD/db/schema:/schema:ro" postgres:18.7-trixie
until docker exec "$C" pg_isready -h 127.0.0.1 -U postgres; do sleep 0.5; done

# 続けて 2 回流す。NG が出なければよい
for i in 1 2; do
  docker exec "$C" bash -c 'args=(); for f in /schema/*.sql; do args+=(-f "$f"); done
    psql -h 127.0.0.1 -U postgres --no-psqlrc --quiet --single-transaction -v ON_ERROR_STOP=1 "${args[@]}"' || echo "NG $i"
done

# 索引のない外部キー、使わない型、DB の時計を使う既定値。何も出なければよい
docker exec -i "$C" psql -h 127.0.0.1 -U postgres --no-psqlrc -At -v ON_ERROR_STOP=1 <<'SQL'
SELECT 'NG 索引', c.conrelid::regclass, c.conname FROM pg_constraint c
WHERE c.contype = 'f' AND NOT EXISTS (
  SELECT 1 FROM pg_index i WHERE i.indrelid = c.conrelid AND i.indkey[0] = c.conkey[1]
);
SELECT 'NG 型', table_name, column_name, data_type FROM information_schema.columns
WHERE table_schema = 'public'
  AND data_type IN ('timestamp without time zone', 'time with time zone', 'real', 'double precision', 'character');
SELECT 'NG 既定値', table_name, column_name, column_default FROM information_schema.columns
WHERE table_schema = 'public' AND column_default ~* '\mnow\(|\mcurrent_|_timestamp\(';
SQL

docker stop "$C" # 止めると消える
```

- イメージのバージョンは `compose.yaml` に合わせる
- 索引の検査は、外部キーの先頭の列だけを見る。複数の列の外部キーは、目でも確かめる

## 公式ドキュメント

- [制約](https://www.postgresql.org/docs/18/ddl-constraints.html): `CHECK`、`UNIQUE`、外部キーを書くとき
- [日時の型](https://www.postgresql.org/docs/18/datatype-datetime.html): 日時の列を足すとき
- [数の型](https://www.postgresql.org/docs/18/datatype-numeric.html): 数の列を足すとき
- [IDENTITY の列](https://www.postgresql.org/docs/18/ddl-identity-columns.html): 番号の振り方を決めるとき
- [DROP TABLE](https://www.postgresql.org/docs/18/sql-droptable.html): 作り直しの順番を変えるとき
