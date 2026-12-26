# PR の CI が呼ばないレシピ
import 'local.just'

# PR と main への push で動く CI が呼ばない、検証用のレシピ
import 'verify.just'

# レシピの一覧を表示する
default:
    @just --list

# 単体テストを ASan と UBSan 付きで動かす ("auth friend" のように渡すと、それを使うテストだけ)
test-unit modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/test-labeled.sh asan unit {{ quote(modules) }}

# 単体テストを TSan 付きで動かす (モジュールの渡し方は test-unit と同じ)
test-unit-tsan modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/test-labeled.sh tsan unit {{ quote(modules) }}

# 使い捨ての PostgreSQL を起動し、DB の結合テストを ASan と UBSan 付きで動かす (モジュールの渡し方は test-unit と同じ)
test-db modules="":
    scripts/heavy.sh scripts/test-db.sh asan {{ quote(modules) }}

# CI のジョブとテストの選び方を、期待の表と比べる
ci-changes-test:
    scripts/ci-changes-test.sh

# フックの試験を動かす
hooks-test:
    python3 .claude/hooks/reviewer_readonly_test.py

# C++ のコードが整形済みかを確かめる
fmt-check:
    scripts/toolchain-run.sh scripts/format.sh check

# PR で変えた .cpp と、変えたヘッダーのモジュールの .cpp を静的解析する (判定できないときは、すべて。"1/3" のように渡すと、3 つに分けた 1 つ目だけ)
tidy-pr shard="":
    scripts/heavy.sh scripts/ci-tidy.sh {{ quote(shard) }}

# 範囲 for の寿命の検査が、誤りの形だけを見つけ、失敗にすべき場合に失敗するかを確かめる (.clang-tidy、scripts/tidy-*.sh、clang のバージョンを変えたときに動かす)
verify-range-for:
    scripts/heavy.sh scripts/toolchain-run.sh scripts/verify-range-for.sh

# Go のコードの書式と lint を検査する
[working-directory('tools/sqlgen')]
go-lint:
    golangci-lint run

# Go のテストを動かす (db/schema/ だけの変更ではキャッシュが無効にならないので、毎回動かす)
go-test:
    scripts/heavy.sh go -C tools/sqlgen test -count=1 ./...

# go.mod と go.sum の依存に過不足がないかを確かめる
go-mod-check:
    go -C tools/sqlgen mod tidy -diff

# API の定義 (docs/api/*.openapi.yaml) の形式、キーの重複、サーバーの登録との一致を検査する
api-check:
    scripts/api-check.sh

# YAML を yamllint で検査する (書式は見ない。まだコミットしていないファイルも含む)
yaml-lint:
    scripts/yaml-lint.sh

# シェルのファイルを shellcheck で検査する (まだコミットしていないファイルも含む)
shell-lint:
    shellcheck $(git ls-files --cached --others --exclude-standard '*.sh')

# workflow の構文を actionlint で検査する
workflow-lint:
    actionlint

# workflow の安全性を zizmor で検査する (--strict-collection: 読めないファイルを飛ばさずに失敗させる)
workflow-audit:
    zizmor --strict-collection .github/workflows

# action が lockfile で固定され、タグの中身が変わっていないかを確かめる
actions-lock-check:
    gh actions-lock --verify

# マスター、共有の表、ユーザーの SQL を 2 回生成し、出力が同じになるかを確かめる
db-gen-check:
    scripts/heavy.sh scripts/db-gen-check.sh

# テーブルを作り直し、SQL を生成してデータを入れる。最初は all を使う (サーバーは止めておく): master、users、all
db-load target="":
    scripts/heavy.sh scripts/db-load.sh {{ quote(target) }}

# PostgreSQL だけを起動し、接続できるまで待つ
db-up:
    scripts/db-up.sh

# PostgreSQL のログを表示する
db-logs:
    docker compose logs --no-color db

# サーバーのログを表示する
server-logs:
    docker compose logs --no-color server

# サーバーのイメージをビルドする
server-image:
    scripts/heavy.sh docker compose build server

# サーバーのイメージのビルドを、PostgreSQL の起動とデータの投入と同時に動かす (CI だけで使う。DB の表をすべて作り直す)
ci-server-image:
    scripts/heavy.sh scripts/ci-server-image.sh

# サーバーをビルドして起動し、応答と、止めたときの終了コードを確かめる (先に just db-load all でデータを入れておく。動いているサーバーは止まる。DB のデータは変えない)
server-check:
    scripts/heavy.sh scripts/server-check.sh
