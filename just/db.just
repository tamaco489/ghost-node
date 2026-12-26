# PostgreSQL と SQL の生成の確認のレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# マスター、共有の表、ユーザーの SQL を 2 回生成し、出力が同じになるかを確かめる
[group('db')]
db-gen-check:
    scripts/heavy.sh scripts/db-gen-check.sh

# PostgreSQL のログを表示する
[group('db')]
db-logs:
    docker compose logs --no-color db
