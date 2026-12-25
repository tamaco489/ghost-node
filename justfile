# レシピの一覧を表示する
default:
    @just --list

# PostgreSQL、サーバーの順に起動する (最初に just db-load all でデータを入れておく)
up: db-up server-up

# サーバー、PostgreSQL の順に止める (データは残る)
down: server-down db-down

# サーバーとテストをビルドする (サニタイザーなし)
build:
    scripts/toolchain-run.sh scripts/build.sh release

# 単体テストを ASan と UBSan 付きで動かす
test-unit:
    scripts/toolchain-run.sh scripts/test-unit.sh asan

# 単体テストを TSan 付きで動かす
test-unit-tsan:
    scripts/toolchain-run.sh scripts/test-unit.sh tsan

# 使い捨ての PostgreSQL を起動し、DB の結合テストを ASan と UBSan 付きで動かす
test-db:
    scripts/test-db.sh asan

# 使い捨ての PostgreSQL にデータを入れてサーバーを起動し、シナリオテストを ASan と UBSan 付きで動かす (手元の Go も使う)
test-scenario:
    scripts/test-scenario.sh asan

# 使い捨ての PostgreSQL にデータを入れてサーバーを起動し、シナリオテストを TSan 付きで動かす (手元の Go も使う)
test-scenario-tsan:
    scripts/test-scenario.sh tsan

# C++ のコードを整形する
fmt:
    scripts/toolchain-run.sh scripts/format.sh fix

# C++ のコードが整形済みかを確かめる
fmt-check:
    scripts/toolchain-run.sh scripts/format.sh check

# C++ のコードを clang-tidy で検査する
tidy:
    scripts/toolchain-run.sh scripts/tidy.sh

# Go のコードの書式と lint を検査する
[working-directory('tools/sqlgen')]
go-lint:
    golangci-lint run

# Go のテストを動かす (db/schema/ だけの変更ではキャッシュが無効にならないので、毎回動かす)
go-test:
    go -C tools/sqlgen test -count=1 ./...

# go.mod と go.sum の依存に過不足がないかを確かめる
go-mod-check:
    go -C tools/sqlgen mod tidy -diff

# Go のコードに古い書き方がないかを確かめる
go-fix-check:
    go -C tools/sqlgen fix -diff ./...

# マスター、共有の表、ユーザー 5 万人の、投入用の SQL を生成する (手元の Go で動く)
db-gen:
    scripts/db-gen.sh

# マスター、共有の表、ユーザーの SQL を 2 回生成し、出力が同じになるかを確かめる
db-gen-check:
    scripts/db-gen-check.sh

# テーブルを作り直し、SQL を生成してデータを入れる。最初は all を使う (サーバーは止めておく): master、users、all
db-load target="":
    scripts/db-load.sh {{ quote(target) }}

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
server-up: db-up
    docker compose up --build --wait server

# サーバーのログを表示する
server-logs:
    docker compose logs --no-color server

# サーバーをビルドして起動し、応答と、止めたときの終了コードを確かめる (先に just db-load all でデータを入れておく。動いているサーバーは止まる。DB のデータは変えない)
server-check:
    scripts/server-check.sh

# サーバーをビルドして起動し、管理 API で設定した遅延が外から測っても設定どおりに出るかを確かめる (先に just db-load all でデータを入れておく。5 分から 8 分かかり、測る間はほかの重い処理を動かさない)
verify-latency: server-up
    scripts/verify-latency.sh

# サーバーをビルドして起動し、接続の使い回し、切断、上限、期限の動きと /metrics の接続の数を確かめる (先に just db-load all でデータを入れておく。2 分半ほどかかり、その間はほかの重い処理を動かさず、負荷用のポートにつながない)
verify-connections: server-up
    scripts/verify-connections.sh

# サーバーを止めて、コンテナを消す
server-down:
    docker compose down server
