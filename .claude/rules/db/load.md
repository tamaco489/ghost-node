---
paths:
  - "db/**/*"
  - "scripts/db-*.sh"
---

# DB へのデータ投入の規約

## 対象

- psql でのテーブルの作り直しと、データの投入
- テーブルの定義は `.claude/rules/db/schema.md` も読む
- PostgreSQL のコンテナの設定は `.claude/rules/container/docker.md` も読む
- シェルの書き方は `.claude/rules/code/justfile.md`、SQL の生成は `.claude/rules/go/sqlgen.md` も読む

## 守ること

### psql

- いつも `--no-psqlrc --single-transaction -v ON_ERROR_STOP=1 -f <ファイル>` を付ける。`ON_ERROR_STOP` がないと、SQL が失敗して 1 行も入らなくても、終了コードは 0 になる
- SQL のファイルに `BEGIN` と `COMMIT` を書かない。`--single-transaction` とぶつかる
- SQL をパイプで渡さない。文の切れ目で途切れると、そこまでが確定し、終了コードも 0 になる。SQL のディレクトリを読み取り専用でマウントし、`-f` を並べる
- 接続先は Compose のサービスに固定する。`DROP` を含む処理では、`lock_timeout` も付ける
- コンテナの中の `psql` にも `-h 127.0.0.1` を付ける。付けないと、初期化中の一時的なサーバーにつながることがある
- 投入のあとに `ANALYZE` を実行する。統計がないと実行計画が悪くなり、負荷テストの結果が揺れる

## 検証

| 確認すること | コマンド                  | ファイルの変更 |
| ------------ | ------------------------- | -------------- |
| シェルの検査 | `shellcheck scripts/*.sh` | なし           |

- 投入の処理を変えたら、わざと壊した SQL で、終了コードが 0 以外になり、データが変わらないことを確かめる

## 公式ドキュメント

- [psql](https://www.postgresql.org/docs/18/app-psql.html): 投入のコマンドを変えるとき
- [データの投入](https://www.postgresql.org/docs/18/populate.html): 投入を速くしたいとき
