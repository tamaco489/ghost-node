---
paths:
  - ".github/workflows/ci-*.{yml,yaml}"
  - "scripts/ci-*.sh"
---

# CI の規約

## 対象

- `.github/workflows/ci-*.yaml` と `scripts/ci-*.sh`
- `.claude/rules/github-actions/common.md` も読む。サニタイザーの決まりは `.claude/rules/cpp/test.md`、コンテナの決まりは `.claude/rules/container/docker.md` にある

## 守ること

### ビルドの環境

- C++ は、手元と同じ Dockerfile のイメージを CI でも使い (キャッシュがなければビルドする)、そのコンテナの中でビルドとテストをする。コンパイラー、clang-format、clang-tidy のバージョンは Dockerfile だけに書く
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

### PR と `main` で動かすもの

| 検査                            | PR                                                       | `main` への push |
| ------------------------------- | -------------------------------------------------------- | ---------------- |
| 書式                            | 動かす                                                   | 動かす           |
| clang-tidy                      | 変えた `.cpp`                                            | すべて           |
| 単体テストと結合テスト (ASan)   | 変えたモジュールと、それに依存するモジュール             | すべて           |
| 単体テスト (TSan)               | `server`、`sim`、`db` のモジュールを変えたときだけ、同上 | すべて           |
| シナリオテスト (ASan、TSan)     | 動かさない                                               | 動かす           |
| Release のビルド                | 動かさない                                               | 動かす           |
| サーバーのイメージと PostgreSQL | 動かす                                                   | 動かす           |

- PR では、変えたファイルを読まない検査を飛ばす。モジュールに割り当てられないファイルを変えた PR では、ASan の単体テストと結合テスト、TSan の単体テストを、すべて動かす
- `libs/app/` の `main.cpp` は、単体テストと結合テストのどれにも入らない。PR で必ずビルドするのは、サーバーのイメージのジョブだけなので、このジョブを PR から外さない
- シナリオテストは、どの PR でも動かさない。`tests/scenario/` か `scripts/test-scenario.sh` を変えたときだけ、マージの前に手元で `just test-scenario` を動かす。ほかの変更による失敗は、`main` の実行で見つけて直す

### ジョブの絞り込み

- PR で飛ばすジョブは、各 workflow の先頭のジョブが `scripts/ci-changes.sh` で選び、ほかのジョブは `needs` と `if` で飛ばす
- 一覧には、ジョブが読まないと分かっているファイルを書く。読むファイルの一覧にすると、新しいファイルの変更で検査が飛ぶ
- ジョブや、ジョブが読むファイル (レシピ、スクリプト、Dockerfile、テストが開くファイル) を足したり変えたりしたら、一覧を見直す
- 条件は `if: ${{ !cancelled() && needs.changes.outputs.<名前> != 'false' }}` と書く。`needs` だけだと、選ぶジョブが失敗したときに飛ばされ、必須のチェックでは成功の扱いになる
- `main` への push では、すべてのジョブを動かす
- テストの範囲は、`scripts/ci-changes.sh` が変えたモジュールを `modules` に書き、`just test-unit "$MODULES"` のように渡して絞る。`modules` が空なら、すべてを動かす
- 依存するモジュールを手で並べない。`scripts/test-labeled.sh` が、CMake の作ったビルドのグラフから、変えたモジュールのコードをリンクするテストを `ninja -t multi-inputs` で選ぶ
- `libs/<モジュール>/` の外のファイル (`CMakeLists.txt`、`cmake/`、`Dockerfile`、`db/`、workflow、スクリプトなど) は、読まないと分かっているものを除いて、すべてのテストを動かす
- PR の clang-tidy は、変えた `.cpp` だけを検査する (`scripts/ci-tidy.sh`)。`main` と、結果が変わらないと分かっていないファイル (ヘッダー、`.clang-tidy`、CMake の設定、Dockerfile など) を変えた PR と、差分が分からないときは、すべてを検査する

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

### 時間

- PR の各ジョブは、ランナーの待ちを除いて 5 分以内にする。超える変更を入れるときは、超える場合と理由を PR に書く
- 時間は、ジョブの `startedAt` から `completedAt` で測る。内訳は、ステップの時刻とログで見る

  ```sh
  gh run view <実行の ID> --json jobs \
    --jq '.jobs[] | "\(.name) \((.completedAt | fromdate) - (.startedAt | fromdate))s"'
  ```

- ジョブやステップを足すときは、足す前後の時間を比べる。同じコードを別の設定でコンパイルするジョブを、安易に足さない

### キャッシュ

- ccache と道具のイメージを保存するのは `main` への push だけにし、PR は `actions/cache/restore` で読むだけにする。PR ごとに保存すると、10 GB の枠から `main` のキャッシュが追い出される
- 同じキーは上書きできない。ccache のキャッシュは、キーの末尾に `github.sha` を付け、`restore-keys` で前のものを拾う
- ccache のキャッシュは、サニタイザーの種類ごとにキーを分ける。大きさの上限は `scripts/toolchain-run.sh` で決める
- ccache を Dockerfile の `RUN --mount=type=cache` に置かない。既定では GitHub Actions のキャッシュに残らず、毎回空になる
- 道具のイメージのキーは、週 (`date -u +%G-%V`) と `Dockerfile` のハッシュにする。週を入れないと、apt のパッケージが古いまま残る。`restore-keys` は付けない。`toolchain` の段がほかのファイルを読むようになったら、そのファイルもキーに入れる
- 効いていることをログで確かめる。ccache は `scripts/build.sh` が出す統計の `Hits`、道具のイメージは `Load the toolchain image` のステップを見る
- キャッシュがなくても、遅くなるだけで通るようにする。`fail-on-cache-miss` は使わない

## 公式ドキュメント

- [必須のチェックの問題の調べ方](https://docs.github.com/en/pull-requests/how-tos/merge-and-close-pull-requests/troubleshooting-required-status-checks): `paths` や条件を足すとき
- [Concurrency](https://docs.github.com/en/actions/concepts/workflows-and-actions/concurrency): 取り消しの条件を変えるとき
- [setup-go](https://github.com/actions/setup-go): Go のジョブを変えるとき
- [Dependency caching](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching): キャッシュを足すとき
- [GitHub Actions での Docker のキャッシュ](https://docs.docker.com/build/ci/github-actions/cache/): イメージのビルドを速くするとき
- [Ninja の手引き](https://ninja-build.org/manual.html#_extra_tools): テストの選び方を変えるとき
- [actions/cache](https://github.com/actions/cache): キャッシュのステップを変えるとき
- [ccache の手引き](https://ccache.dev/manual/latest.html): ccache の設定を変えるとき
