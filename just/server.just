# サーバーのイメージと起動の確認のレシピ。
# PR の CI が呼ぶものだけを書く。justfile が読み込む。
# just/local.just と just/verify.just のレシピには依存させない。
# DOC: https://just.systems/man/en/imports.html

# サーバーのログを表示する
[group('server')]
server-logs:
    docker compose logs --no-color server

# サーバーのイメージをビルドする
[group('server')]
server-image:
    scripts/heavy.sh docker compose build server

# サーバーのイメージのビルドを、PostgreSQL の起動とデータの投入と同時に動かす (CI だけで使う。DB の表をすべて作り直す)
[group('server')]
ci-server-image:
    scripts/heavy.sh scripts/ci-server-image.sh

# サーバーをビルドして起動し、応答と、止めたときの終了コードを確かめる (先に just db-load all でデータを入れておく。動いているサーバーは止まる。DB のデータは変えない)
[group('server')]
server-check:
    scripts/heavy.sh scripts/server-check.sh
