---
paths:
  - ".github/workflows/ci-*.{yml,yaml}"
  - "scripts/ci-changes.sh"
---

# CI の規約

## 対象

- `.github/workflows/ci-*.yaml` と `scripts/ci-changes.sh`
- `.claude/rules/github-actions/common.md` も読む。サニタイザーの決まりは `.claude/rules/cpp/test.md`、コンテナの決まりは `.claude/rules/container/docker.md` にある

## 守ること

### ビルドの環境

- C++ は、手元と同じ Dockerfile を CI でもビルドし、そのコンテナの中でビルドとテストをする。コンパイラー、clang-format、clang-tidy のバージョンは Dockerfile だけに書く
- macOS のランナーと、OS の matrix は使わない
- コンテナの中か外かは `just` のレシピに閉じ込め、workflow に `docker` のコマンドを並べない

### 動かし方

- `pull_request` と、`main` への push で動かす
- 古い実行を取り消すのは PR だけにする。`main` で取り消すと、どのコミットで壊れたか分からなくなる

  ```yaml
  concurrency:
    group: ${{ github.workflow }}-${{ github.event.pull_request.number || github.sha }}
    cancel-in-progress: ${{ github.event_name == 'pull_request' }}
  ```

- 必須のチェックにする workflow には `paths` を付けない。飛ばされると、待ちのまま残ってマージできない
- 必須のチェックの名前になるので、ジョブの `name` を安易に変えない

### ジョブの絞り込み

- PR で飛ばすジョブは、各 workflow の先頭のジョブが `scripts/ci-changes.sh` で選び、ほかのジョブは `needs` と `if` で飛ばす
- 一覧には、ジョブが読まないと分かっているファイルを書く。読むファイルの一覧にすると、新しいファイルの変更で検査が飛ぶ
- ジョブや、ジョブが読むファイル (レシピ、スクリプト、Dockerfile、テストが開くファイル) を足したり変えたりしたら、一覧を見直す
- 条件は `if: ${{ !cancelled() && needs.changes.outputs.<名前> != 'false' }}` と書く。`needs` だけだと、選ぶジョブが失敗したときに飛ばされ、必須のチェックでは成功の扱いになる
- `main` への push では、すべてのジョブを動かす

### テスト

- 書式と静的解析、テスト、サニタイザーは別のジョブにする。ASan と TSan もジョブを分ける
- matrix を使うときは `fail-fast: false` にする
- 失敗したテストを自動で再試行しない
- DB やサーバーの起動を、決まった時間の `sleep` で待たない。`compose.yaml` のサービスは `docker compose up --wait` を使う
- テスト用に `docker run` で起動する使い捨ての PostgreSQL は、期限を付けて `pg_isready -h 127.0.0.1` が通るまで待つ。期限を過ぎたら、ログを出して失敗にする
- サーバーを動かすテストは、失敗したときに `docker compose logs --no-color` を出す。公開のログになるので、サーバーが機密情報を出さないことが前提になる

### Go

- `actions/setup-go` には、`go-version-file` と `cache-dependency-path` の両方に `tools/sqlgen/go.mod` を書く。`go.mod` が直下にないので、書かないとキャッシュが効かず、警告だけで進む
- golangci-lint のバージョンを固定する。対象の Go 以上のバージョンでビルドされたものを使う

### キャッシュ

- 最初は入れない。待ち時間が問題になってから足し、効いていることをログで確かめる
- 同じキーは上書きできない。ビルドのキャッシュは、キーの末尾に `github.sha` を付け、`restore-keys` で前のものを拾う
- ccache を Dockerfile の `RUN --mount=type=cache` に置かない。既定では GitHub Actions のキャッシュに残らず、毎回空になる

## 公式ドキュメント

- [必須のチェックの問題の調べ方](https://docs.github.com/en/pull-requests/how-tos/merge-and-close-pull-requests/troubleshooting-required-status-checks): `paths` や条件を足すとき
- [Concurrency](https://docs.github.com/en/actions/concepts/workflows-and-actions/concurrency): 取り消しの条件を変えるとき
- [setup-go](https://github.com/actions/setup-go): Go のジョブを変えるとき
- [Dependency caching](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching): キャッシュを足すとき
- [GitHub Actions での Docker のキャッシュ](https://docs.docker.com/build/ci/github-actions/cache/): イメージのビルドを速くするとき
