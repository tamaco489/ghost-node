# PostgreSQL とデータの投入のレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# マスター、共有の表、ユーザーの SQL を 2 回生成し、出力が同じになるかを確かめる
[group('db')]
db-gen-check:
    scripts/heavy.sh scripts/db-gen-check.sh

# テーブルを作り直し、SQL を生成してデータを入れる。最初は all を使う (サーバーは止めておく): master、users、all
[group('db')]
db-load target="":
    scripts/heavy.sh scripts/db-load.sh {{ quote(target) }}

# PostgreSQL だけを起動し、接続できるまで待つ
[group('db')]
db-up:
    scripts/db-up.sh

# PostgreSQL のログを表示する
[group('db')]
db-logs:
    docker compose logs --no-color db
