# レシピは just/ の下に、領域ごとに分けて書く。
# ここに書くのは、import の一覧、設定、default、up、down だけ。
# DOC: https://just.systems/man/en/imports.html
# DOC: https://just.systems/man/en/groups.html

# PR の CI が呼ぶレシピ
import 'just/cpp.just'
import 'just/test.just'
import 'just/go.just'
import 'just/api.just'
import 'just/lint.just'
import 'just/db.just'
import 'just/server.just'

# PR の CI が呼ばないレシピ
import 'just/local.just'

# PR と main への push で動く CI が呼ばない、検証用のレシピ
import 'just/verify.just'

# レシピの一覧を表示する
default:
    @just --list

# PostgreSQL、サーバーの順に起動する (最初に just db-load all でデータを入れておく)
[group('server')]
up: server-up

# サーバー、PostgreSQL の順に止める (データは残る)
[group('server')]
down: server-down db-down
