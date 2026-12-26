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

- `pull_request` と、`main` への push で動かす。時間がかかり、毎回は要らない確認は、手動 (`workflow_dispatch`) だけで動かす (`ci-same-seed.yaml`)
- 古い実行を取り消すのは PR だけにする。`main` で取り消すと、どのコミットで壊れたか分からなくなる

  ```yaml
  concurrency:
    group: ${{ github.workflow }}-${{ github.event.pull_request.number || github.sha }}
    cancel-in-progress: ${{ github.event_name == 'pull_request' }}
  ```

- 必須のチェックにする workflow には `paths` を付けない。飛ばされると、待ちのまま残ってマージできない
- 必須のチェックの名前になるので、ジョブの `name` を安易に変えない
- PR で動くジョブの名前を変えるか、足すか、消すときは、GitHub のルールセット `main-checks` の必須のチェックも直す (直すのはユーザー。PR の本文と報告に、直すチェックの名前を書いて頼む)。直さないと、古い名前を待ち続けてマージできないか、足したジョブが失敗してもマージできる。まとめるジョブの `needs` に入れて結果を見るジョブは、ルールセットに登録しない

### PR と `main` で動かすもの

| 検査                          | PR                                                        | `main` への push |
| ----------------------------- | --------------------------------------------------------- | ---------------- |
| 書式                          | 動かす                                                    | 動かす           |
| clang-tidy                    | 変えた `.cpp` と、変えたヘッダーのモジュールの `.cpp`     | すべて           |
| 静的解析が誤りを見つけるか    | 静的解析のジョブを動かすとき (`just verify-range-for`)    | 動かす           |
| 単体テストと結合テスト (ASan) | 変えたモジュールと、それに依存するモジュール              | すべて           |
| 単体テスト (TSan)             | `server`、`sim`、`db` のモジュールを変えたときだけ、同上  | すべて           |
| シナリオテスト (ASan、TSan)   | 動かさない                                                | 動かす           |
| API の定義とサーバーの照合    | 動かさない                                                | 動かす           |
| Release のビルド              | 動かさない                                                | 動かす           |
| サーバーのイメージのビルド    | 動かす                                                    | 動かす           |
| データの投入と `server-check` | DB、Go のツール、Compose、Dockerfile などを変えたときだけ | 動かす           |
| シェルと workflow の静的解析  | シェル、workflow、`justfile` などを変えたときだけ         | 動かす           |
| フックの試験                  | 上の行と同じジョブ。フックを変えたときも                  | 動かす           |
| API の定義の形式と一覧        | 定義、`main.cpp`、検査のスクリプトなどを変えたときだけ    | 動かす           |
| YAML の静的解析               | YAML と、この検査を動かすファイルを変えたときだけ         | 動かす           |

- 右の列は、文書だけの push を除く (「ジョブの絞り込み」)
- PR で動かしてよいのは、変えたもので結果が変わりうる検査だけ。それ以外は `main` に回す
- モジュールに割り当てられないファイルを変えた PR では、ASan の単体テストと結合テスト、TSan の単体テストを、すべて動かす。結合テストだけが読む `db/schema/` と `compose.yaml` では、結合テストだけをすべて動かす
- CI の動かし方だけを決めるファイル (`scripts/ci-lib.sh` の `is_ci_runner`) を変え、C++ のコード、ビルドの設定、テストが読むほかのファイルを変えていない PR では、小さいモジュールのテストと、1 つの `.cpp` の静的解析で、動くことだけを確かめる。すべてを動かして初めて分かる誤りは、`main` の実行で見つける
- `is_ci_runner` にファイルを足すのは、その上のコメントの条件に当てはまるときだけにする。迷うものは足さない
- `libs/app/` の `main.cpp` は、単体テストと結合テストのどれにも入らない。PR で必ずビルドするのは、サーバーのイメージのジョブだけなので、このジョブを PR から外さない
- シナリオテストは、どの PR でも動かさない。重いので手元で流すことも求めず、`main` の実行で確かめる。失敗は、`main` の実行の結果を見て、原因の変更を出した担当が直す。原因を調べるときは、手元で `just test-scenario` (TSan の失敗は `just test-scenario-tsan`) を流してよい
- `tests/api/`、`scripts/test-api.sh`、`docs/api/*.openapi.yaml` を変えたときは、マージの前に手元で `just test-api` を動かす

### ジョブの絞り込み

- PR で飛ばすジョブは、各 workflow の先頭のジョブが `scripts/ci-changes.sh` で選び、ほかのジョブは `needs` と `if` で飛ばす
- 一覧には、ジョブが読まないと分かっているファイルを書く。読むファイルの一覧にすると、新しいファイルの変更で検査が飛ぶ。YAML の検査だけは、対象が名前で決まるので、読むファイルを書く (`select_yaml`)
- ジョブ、レシピ、スクリプト、共有のファイルを足したり、ジョブが読むファイルを変えたりしたら、一覧を見直し、`scripts/ci-changes-test.sh` の期待の表にも 1 行足す
- 機能を足すたびに変える共有のファイル (`libs/CMakeLists.txt` など) で全部が動くなら、そのファイルの扱いを直す。放っておくと、ほとんどの PR で絞り込みが効かない
- 選び方を変えたら、直近のマージ済みの機能の PR 10 件以上に `scripts/ci-replay.sh` で当てはめ、絞り込めた件数を PR に書く。共通の土台 (`http`、`db`、`server`、`sim`) を変えた PR は、ほとんどのテストが動くので、分けて数える。作った例だけでは、実際の PR で効かないことに気付けない
- 選んだものと、テストをすべて動かす原因のファイルは、`Select C++ jobs` の概要で見る。ファイル名は外から来る値なので、`scripts/ci-lib.sh` の `set_printable` を通して出す
- 条件は `if: ${{ !cancelled() && needs.changes.outputs.<名前> != 'false' }}` と書く。`needs` だけだと、選ぶジョブが失敗したときに飛ばされ、必須のチェックでは成功の扱いになる
- `main` への push では、すべてのジョブを動かす。変えたファイルがすべて文書 (`scripts/ci-lib.sh` の `is_document`) のときだけ、それを読む検査に絞る。API の定義 (`docs/api/*.openapi.yaml`) は、`main` だけで動く照合が読むので、文書とみなさない
- 文書だけの push とみなすのは、マージコミットの 1 つ目の親が、前の push のコミット (`github.event.before`) と同じときだけにする。違えば、差分にない変更も含むので、すべてを動かす
- 文書だけの push が成功しても、前の `main` の実行が成功したとは限らない。`main` の実行が取り消しか失敗で終わったら、文書だけの push では確かめ直されないので、`gh run rerun <ID>` で流し直す
- `main` だけで動かすジョブにも、`needs` と、文書だけの push で飛ばす `if` を書く
- `scripts/ci-changes.sh` と `scripts/ci-lib.sh` の変更では、それを読む検査だけを動かす。選び方の誤りは、`CI job selection` の期待の表で見つける
- テストの範囲は、`scripts/ci-changes.sh` がテストの種類ごとに `unit_modules` などに書き、`just test-unit "$MODULES"` のように渡して絞る。空なら、すべてを動かす
- テストと、`src/` の `test_` で始まるヘッダーだけを変えたモジュールは `<モジュール>:test` と書き、依存するモジュールのテストを動かさない。名前の決まりは `.claude/rules/cpp/test.md` にある
- 依存するモジュールを手で並べない。`scripts/test-labeled.sh` が、CMake の作ったビルドのグラフから、変えたモジュールのコードをリンクするテストを `ninja -t multi-inputs` で選ぶ
- `libs/<モジュール>/` の外のファイルは、読まないと分かっているものと、`is_ci_runner` のファイルを除いて、すべてのテストを動かす
- PR の clang-tidy は、変えた `.cpp` と、変えたヘッダーや `CMakeLists.txt` と同じモジュールの `.cpp` を検査する (`scripts/ci-tidy.sh`)。同じモジュールの `.cpp` が読まないヘッダーなら、実際に読む `.cpp` も検査する。`.clang-tidy`、直下の `CMakeLists.txt`、`cmake/`、`Dockerfile` などを変えた PR と、差分が分からないときは、すべてを検査する

### テスト

- 書式、静的解析、テスト、サニタイザーは別のジョブにする。ASan と TSan もジョブを分ける
- matrix を使うときは `fail-fast: false` にする
- 静的解析は、matrix で組に分けて並列に動かす。`.cpp` の配り方は `scripts/tidy-run.sh` が決める。組を増やすときは、matrix の `shard` に足すだけにする
- 分けたジョブを 1 つの必須のチェックにまとめるジョブは、`if` に `always()` を書き、検査を動かすジョブの `result` がすべて `success` のときだけ成功にする。選ぶジョブは、`if` の条件に使うだけにする。`always()` を書かないと、依存先が失敗か取り消しのときに飛ばされ、必須のチェックでは成功の扱いになる
- 動かないまま成功しうる検査は、誤りを書いたファイルが失敗することを、同じ CI で毎回確かめる (`just verify-range-for`)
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
- ccache は、`main` でも、PR が動かすテストの直後に保存する。シナリオテストと API の照合のあとにすると、その間の PR が古いキャッシュを使う。シナリオテストのビルドの結果は残らず、`main` で毎回コンパイルする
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
