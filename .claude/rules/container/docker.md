---
paths:
  - "**/Dockerfile*"
  - "**/*.Dockerfile"
  - "**/*.dockerignore"
  - "**/.dockerignore"
  - "**/compose*.{yml,yaml}"
---

# コンテナの規約

## 対象

- Dockerfile、`.dockerignore`、`compose.yaml`
- データの投入は `.claude/rules/db/load.md`、CI でのビルドは `.claude/rules/github-actions/ci.md` も読む

## 特性

- サーバーは、手元でも CI でもコンテナの中で動かす。C++ のビルドとテストも、同じ Dockerfile から作るコンテナの中で行う
- 手元は arm64、CI は x64 になる。どちらでもビルドできるようにする
- コンパイラー、clang-format、clang-tidy、clang-query のバージョンは、Dockerfile だけで決める

## 守ること

### Dockerfile

- ビルド用と実行用の段を分ける。実行用には、実行ファイルと、動かすのに必要なものだけを入れる
- 実行用の段では `USER` で root 以外にする。UID と GID は数字で決める
- `ENTRYPOINT` と `CMD` は `["/app"]` のように配列の形で書く。シェルの形だと、`SIGTERM` がサーバーに届かず、強制終了になる
- 機密情報を `ENV`、`ARG`、`COPY` で入れない。`ARG` の値も、イメージの履歴から読める。ビルドに要るときは `RUN --mount=type=secret` を使う
- `apt-get update` と `apt-get install -y --no-install-recommends` は、同じ `RUN` に書く。分けると、古い一覧のキャッシュが使われる
- 前の段から入れたファイルを、後の `RUN` で消したり権限を変えたりしない。前の層に残る。権限は `COPY --chmod` で付ける
- 変わりにくいもの (道具、依存) を先に、ソースを後に `COPY` する
- `curl ... | sh` のように、中身を確かめられないものを実行しない。外から取るものは、バージョンを指定し、ハッシュを確かめる
- CPU の名前 (`amd64`、`arm64`) を直接書かない。分ける必要があるときは `TARGETARCH` を使う

### イメージのバージョン

- `latest` を使わない。タグとダイジェストの両方を書く
- ダイジェストは、複数の CPU をまとめた索引のものを書く。片方の CPU のものを書くと、手元か CI のどちらかで動かない
- バージョンを上げるときは、タグとダイジェストを一緒に変える。固定すると、土台の脆弱性の修正も自動では入らない

### .dockerignore

- 効くのは、ビルドのコンテキストの直下か、Dockerfile の隣の `<Dockerfile の名前>.dockerignore` だけ。両方あると、後者だけが使われる
- `.env` は `**/.env` と書く。`.env` だけだと、コンテキストの直下のものしか除かれない
- 少なくとも `.git`、`tmp`、`**/.env`、ビルドの出力を除く

### PostgreSQL

- ボリュームは `/var/lib/postgresql` に付ける。17 までの `/var/lib/postgresql/data` に付けると、18 は起動しない
- healthcheck の `pg_isready` に `-h 127.0.0.1` を付ける。初期化中の一時的なサーバーは Unix ソケットだけで待つので、付けないと初期化の途中で成功する

### compose.yaml

- `ports` は `127.0.0.1:` を付けて開く。付けないと、すべてのアドレスで待ち受ける
- DB を使うサービスは、`depends_on` に `condition: service_healthy` を書く
- 起動は `docker compose up --wait` で待つ。healthcheck がないサービスは、動き始めただけで成功になる
- テストに使う設定に `restart:` を書かない。落ちたサーバーが起動し直し、失敗が隠れる
- パスワードを直接書かない。`.env` から読み、`.env` はコミットしない
- 先頭の `version` は書かない。使われておらず、警告が出る

### 消す操作

- `docker compose down --volumes` は DB の中身を消す。手元で実行する前に、ユーザーに確かめる
- `docker system prune` を使わない。ほかのプロジェクトのものも消える

## 検証

| 確認すること           | コマンド                                                     | ファイルの変更 |
| ---------------------- | ------------------------------------------------------------ | -------------- |
| Dockerfile の検査      | `docker build --check -f <Dockerfile> .`                     | なし           |
| 書き方の安全性         | `trivy config --misconfig-scanners dockerfile .`             | なし           |
| Compose の構文         | `docker compose config --quiet`                              | なし           |
| Swagger UI の Compose  | `docker compose --file docs/api/compose.yaml config --quiet` | なし           |
| 起動、応答、終了コード | `just server-check`                                          | なし           |

- `compose.yaml` の `db` か `tests/scenario/compose.yaml` を変えたら、`just test-api` も実行する。このレシピが使う `tests/scenario/compose.yaml` は、`compose.yaml` の `db` を引き継ぐ。シナリオテストは `main` の CI で確かめる (`.claude/rules/github-actions/ci.md`)
- `tests/api/compose.yaml` を変えたら、`just test-api` も実行する
- `--quiet` を外すと、`.env` の値を展開して表示する。ログに残る場所では必ず付ける
- `trivy` が `No version is set` で動かないときは、`asdf list trivy` でバージョンを調べ、`"$(asdf where trivy <バージョン>)/bin/trivy"` で実行する
- 実行用の段を変えたら、`docker stop` で止め、終了コードが 137 (強制終了) でないことを確かめる

## 公式ドキュメント

- [Dockerfile のリファレンス](https://docs.docker.com/reference/dockerfile/): 命令を足すとき、変えるとき
- [Dockerfile の書き方の指針](https://docs.docker.com/build/building/best-practices/): 構成を変えるとき
- [ビルドのコンテキストと .dockerignore](https://docs.docker.com/build/concepts/context/): `COPY` や `.dockerignore` を変えるとき
- [ビルドの検査](https://docs.docker.com/build/checks/): `--check` の指摘を直すとき
- [ビルドの secret](https://docs.docker.com/build/building/secrets/): ビルドに機密情報が要るとき
- [Compose の起動の順番](https://docs.docker.com/compose/how-tos/startup-order/): `depends_on` と healthcheck を変えるとき
- [ポートの公開](https://docs.docker.com/engine/network/port-publishing/): `ports` を変えるとき
- [postgres のイメージの説明](https://github.com/docker-library/docs/blob/master/postgres/content.md): PostgreSQL の設定を変えるとき
