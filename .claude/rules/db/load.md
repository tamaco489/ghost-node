---
paths:
  - "db/**/*"
  - "scripts/db-*.sh"
  - "compose*.{yml,yaml}"
  - "**/Dockerfile*"
---

# DB へのデータ投入と Compose の規約

## 対象

- テーブルの定義、データの投入、PostgreSQL とサーバーのコンテナの設定
- シェルの書き方は `.claude/rules/code/justfile.md`、SQL の生成は `.claude/rules/go/sqlgen.md` も読む

## 守ること

### psql

- いつも `--no-psqlrc --single-transaction -v ON_ERROR_STOP=1 -f <ファイル>` を付ける。`ON_ERROR_STOP` がないと、SQL が失敗して 1 行も入らなくても、終了コードは 0 になる
- SQL のファイルに `BEGIN` と `COMMIT` を書かない。`--single-transaction` とぶつかる
- SQL をパイプで渡さない。文の切れ目で途切れると、そこまでが確定し、終了コードも 0 になる。SQL のディレクトリを読み取り専用でマウントし、`-f` を並べる
- 接続先は Compose のサービスに固定する。`DROP` を含む処理では、`lock_timeout` も付ける
- 投入のあとに `ANALYZE` を実行する。統計がないと実行計画が悪くなり、負荷テストの結果が揺れる

### PostgreSQL のコンテナ

- ボリュームは `/var/lib/postgresql` に付ける。17 までの `/var/lib/postgresql/data` に付けると、18 は起動しない
- `pg_isready` と `psql` に `-h 127.0.0.1` を付ける。初期化中の一時的なサーバーは Unix ソケットだけで待つので、付けないと初期化の途中で成功する
- イメージはタグとダイジェストで固定する。ダイジェストは、複数の CPU をまとめた索引のものを書く。手元は arm64、CI は x64 のため

### Compose

- `ports` は `127.0.0.1:` を付けて開く。付けないと、すべてのアドレスで待ち受ける
- DB を使うサービスは、`depends_on` に `condition: service_healthy` を書く
- 起動は `docker compose up --wait` で待つ。healthcheck がないサービスは、動き始めただけで成功になる
- テストに使う設定に `restart:` を書かない。落ちたサーバーが起動し直し、失敗が隠れる
- パスワードをファイルに直接書かない。`.env` から読み、`.env` はコミットしない
- サーバーの `ENTRYPOINT` は配列の形で書く。シェルの形だと、`SIGTERM` がサーバーに届かない

## 検証

| 確認すること   | コマンド                        | ファイルの変更 |
| -------------- | ------------------------------- | -------------- |
| Compose の構文 | `docker compose config --quiet` | なし           |
| シェルの検査   | `shellcheck scripts/*.sh`       | なし           |

- `--quiet` を外すと、`.env` の値を展開して表示する。ログに残る場所では必ず付ける
- 投入の処理を変えたら、わざと壊した SQL で、終了コードが 0 以外になり、データが変わらないことを確かめる

## 公式ドキュメント

- [psql](https://www.postgresql.org/docs/18/app-psql.html): 投入のコマンドを変えるとき
- [postgres のイメージの説明](https://github.com/docker-library/docs/blob/master/postgres/content.md): コンテナの設定を変えるとき
- [データの投入](https://www.postgresql.org/docs/18/populate.html): 投入を速くしたいとき
- [ポートの公開](https://docs.docker.com/engine/network/port-publishing/): `ports` を変えるとき
