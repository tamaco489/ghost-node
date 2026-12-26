# PR と main への push で動く CI が呼ばない、検証用のレシピ
import 'verify.just'

# レシピの一覧を表示する
default:
    @just --list

# PostgreSQL、サーバーの順に起動する (最初に just db-load all でデータを入れておく)
up: server-up

# サーバー、PostgreSQL の順に止める (データは残る)
down: server-down db-down

# サーバーとテストをビルドする (サニタイザーなし。"auth friend" のように渡すと、そのモジュールと依存だけで、テストは含まない)
build modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/build.sh release --modules {{ quote(modules) }}

# 単体テストを ASan と UBSan 付きで動かす ("auth friend" のように渡すと、それを使うテストだけ)
test-unit modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/test-labeled.sh asan unit {{ quote(modules) }}

# 単体テストを TSan 付きで動かす (モジュールの渡し方は test-unit と同じ)
test-unit-tsan modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/test-labeled.sh tsan unit {{ quote(modules) }}

# 使い捨ての PostgreSQL を起動し、DB の結合テストを ASan と UBSan 付きで動かす (モジュールの渡し方は test-unit と同じ)
test-db modules="":
    scripts/heavy.sh scripts/test-db.sh asan {{ quote(modules) }}

# 使い捨ての PostgreSQL にデータを入れてサーバーを起動し、シナリオテストを ASan と UBSan 付きで動かす (手元の Go も使う)
test-scenario:
    scripts/heavy.sh scripts/test-scenario.sh asan

# 使い捨ての PostgreSQL にデータを入れてサーバーを起動し、シナリオテストを TSan 付きで動かす (手元の Go も使う)
test-scenario-tsan:
    scripts/heavy.sh scripts/test-scenario.sh tsan

# 使い捨ての PostgreSQL とサーバーを起動し、応答が API の定義と合うかを Schemathesis で確かめる。引数で 1 つに絞れる (例: just test-api "POST /v1/rooms"。手元の Go も使う)
test-api endpoint="":
    scripts/heavy.sh scripts/test-api.sh {{ quote(endpoint) }}

# CI のジョブとテストの選び方を、期待の表と比べる
ci-changes-test:
    scripts/ci-changes-test.sh

# フックの試験を動かす
hooks-test:
    python3 .claude/hooks/reviewer_readonly_test.py

# C++ のコードを整形する
fmt:
    scripts/toolchain-run.sh scripts/format.sh fix

# C++ のコードが整形済みかを確かめる
fmt-check:
    scripts/toolchain-run.sh scripts/format.sh check

# C++ のコードを clang-tidy で検査する
tidy:
    scripts/heavy.sh scripts/toolchain-run.sh scripts/tidy.sh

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

# API の定義を読む Swagger UI を起動する (http://127.0.0.1:18081)
api-docs-up:
    docker compose --file docs/api/compose.yaml up --wait

# Swagger UI を止めて、コンテナを消す
api-docs-down:
    docker compose --file docs/api/compose.yaml down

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

# マスター、共有の表、ユーザー 5 万人の、投入用の SQL を生成する (手元の Go で動く)
db-gen:
    scripts/heavy.sh scripts/db-gen.sh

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

# PostgreSQL を止めて、コンテナを消す (データは残る)
db-down:
    docker compose down db

# 起動している PostgreSQL に psql で接続する
db-psql:
    docker compose exec db psql --no-psqlrc -h 127.0.0.1 -U ghost_node -d ghost_node

# サーバーをビルドして起動し、接続できるまで待つ (PostgreSQL も、動いていなければ起動する)
server-up:
    scripts/heavy.sh just _server-up

# server-up の中身。PostgreSQL の起動も、同じロックの中で行う
_server-up: db-up
    docker compose up --build --wait server

# サーバーのログを表示する
server-logs:
    docker compose logs --no-color server

# サーバーのイメージをビルドする
server-image:
    scripts/heavy.sh docker compose build server

# サーバーをビルドして起動し、応答と、止めたときの終了コードを確かめる (先に just db-load all でデータを入れておく。動いているサーバーは止まる。DB のデータは変えない)
server-check:
    scripts/heavy.sh scripts/server-check.sh

# サーバーを止めて、コンテナを消す
server-down:
    docker compose down server
