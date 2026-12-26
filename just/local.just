# PR の CI が呼ばないレシピ。justfile が読み込む。
# 手元と、main への push で動く CI だけが使う。
# ここだけを変えた PR では、CI の重いジョブが動かない。
# PR の CI が呼ぶレシピは、just/ の領域のファイルに書く。
# main の CI だけが呼ぶレシピは、main の実行で確かめる。
# DOC: https://just.systems/man/en/imports.html

# サーバーとテストをビルドする (サニタイザーなし。"auth friend" のように渡すと、そのモジュールと依存だけで、テストは含まない)
[group('cpp')]
build modules="":
    scripts/heavy.sh scripts/toolchain-run.sh scripts/build.sh release --modules {{ quote(modules) }}

# 使い捨ての PostgreSQL にデータを入れてサーバーを起動し、シナリオテストを ASan と UBSan 付きで動かす (手元の Go も使う)
[group('test')]
test-scenario:
    scripts/heavy.sh scripts/test-scenario.sh asan

# 使い捨ての PostgreSQL にデータを入れてサーバーを起動し、シナリオテストを TSan 付きで動かす (手元の Go も使う)
[group('test')]
test-scenario-tsan:
    scripts/heavy.sh scripts/test-scenario.sh tsan

# 使い捨ての PostgreSQL とサーバーを起動し、応答が API の定義と合うかを Schemathesis で確かめる。引数で 1 つに絞れる (例: just test-api "POST /v1/rooms"。手元の Go も使う)
[group('test')]
test-api endpoint="":
    scripts/heavy.sh scripts/test-api.sh {{ quote(endpoint) }}

# C++ のコードを整形する
[group('cpp')]
fmt:
    scripts/toolchain-run.sh scripts/format.sh fix

# C++ のコードを clang-tidy で検査する
[group('cpp')]
tidy:
    scripts/heavy.sh scripts/toolchain-run.sh scripts/tidy.sh

# API の定義を読む Swagger UI を起動する (http://127.0.0.1:18081)
[group('api')]
api-docs-up:
    docker compose --file docs/api/compose.yaml up --wait

# Swagger UI を止めて、コンテナを消す
[group('api')]
api-docs-down:
    docker compose --file docs/api/compose.yaml down

# マスター、共有の表、ユーザー 5 万人の、投入用の SQL を生成する (手元の Go で動く)
[group('db')]
db-gen:
    scripts/heavy.sh scripts/db-gen.sh

# テーブルを作り直し、SQL を生成してデータを入れる。最初は all を使う (サーバーは止めておく): master、users、all
[group('db')]
db-load target="":
    scripts/heavy.sh scripts/db-load.sh {{ quote(target) }}

# PostgreSQL だけを起動し、接続できるまで待つ
[group('db')]
db-up:
    scripts/db-up.sh

# PostgreSQL を止めて、コンテナを消す (データは残る)
[group('db')]
db-down:
    docker compose down db

# 起動している PostgreSQL に psql で接続する
[group('db')]
db-psql:
    docker compose exec db psql --no-psqlrc -h 127.0.0.1 -U ghost_node -d ghost_node

# サーバーをビルドして起動し、接続できるまで待つ (PostgreSQL も、動いていなければ起動する)
[group('server')]
server-up:
    scripts/heavy.sh just _server-up

# server-up の中身。PostgreSQL の起動も、同じロックの中で行う
_server-up: db-up
    docker compose up --build --wait server

# サーバーを止めて、コンテナを消す
[group('server')]
server-down:
    docker compose down server
