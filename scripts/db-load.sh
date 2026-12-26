#!/usr/bin/env bash
# 投入用の SQL を生成し、テーブルを作り直して、PostgreSQL にデータを入れる。
# SQL の誤りや、ユーザーの表とマスターの食い違いで失敗したら、DB を変えない。
# 最後の VACUUM だけが失敗したときは、データは入っている。
# Ctrl-C などで途中で止めると、コンテナの中の psql が動き続ける。
# 確定することがある。もう一度流せばよい。
# just/local.just の db-load から呼ぶ。
# scripts/test-scenario.sh と scripts/test-api.sh も呼ぶ。
# CI では scripts/ci-server-image.sh も呼ぶ。
# 使い捨ての DB を使う scripts/verify-*.sh も呼ぶ。
# 投入先は、次の環境変数で変わる。
#   COMPOSE_PROJECT_NAME
#   COMPOSE_FILE
#   COMPOSE_ENV_FILES
# 渡さなければ、手元の DB になる。
# 使い方: scripts/db-load.sh <master|users|all>
#   master  マスターと、共有の表を作り直す。ユーザーの表は変えない。
#           加入やスコアなどは、初期状態に戻る
#   users   ユーザーと、共有の表を作り直す。マスターの表は変えない
#   all     すべての表を作り直す。最初の投入で使う
set -euo pipefail

usage="使い方: scripts/db-load.sh <master|users|all>"

if [ "$#" -ne 1 ]; then
  echo "$usage" >&2
  exit 1
fi

# schemas と data は流す順に並べる。
# kept_schema は、作り直さないが、あることを前提にする表の定義
target="$1"
case "$target" in
  master)
    schemas=(schema/master.sql schema/shared.sql)
    data=(generated/master.sql generated/shared.sql)
    kept_schema=schema/users.sql
    ;;
  users)
    schemas=(schema/shared.sql schema/users.sql)
    data=(generated/shared.sql generated/users.sql)
    kept_schema=schema/master.sql
    ;;
  all)
    schemas=(schema/master.sql schema/shared.sql schema/users.sql)
    data=(generated/master.sql generated/shared.sql generated/users.sql)
    kept_schema=
    ;;
  *)
    echo "$usage" >&2
    exit 1
    ;;
esac

cd "$(dirname "$0")/.."

in_db=(docker compose exec -T db)
psql=("${in_db[@]}" psql --no-psqlrc --quiet -v ON_ERROR_STOP=1 -h 127.0.0.1 -U ghost_node -d ghost_node)

# サーバーのコンテナが動いていたら、案内を出して終わる
# 作られただけのコンテナも、起動の途中かもしれないので、動いているとみなす
require_server_stopped() {
  local servers state name
  servers="$(docker compose ps --all --format '{{.State}} {{.Name}}' server)"
  while read -r state name; do
    case "$state" in
      "" | exited | dead) ;;
      *)
        echo "サーバーのコンテナ $name がある (状態: $state)。just server-down で止めてから、もう一度実行する" >&2
        echo "消えなければ、docker stop $name で止める" >&2
        exit 1
        ;;
    esac
  done <<<"$servers"
}

# ユーザーの表とマスターの食い違いを数え、あれば失敗する SQL を出す。
# 見るのは、指すマスターの ID があるかと、所持品の数量と枠の数が合うか。
# 外部キーを張らないので、片方だけを作り直すと、食い違うことがある。
# その食い違いは、ここでしか見つからない。
# ranking_initial_scores は、写しで作る ranking_events と比べる。
# 種類が ranking でないイベントも見つけるため
check_user_tables_sql() {
  cat <<'SQL'
DO $$
DECLARE
  problems text;
BEGIN
  SELECT string_agg(format('%s: %s 件 (例: %s)', problem, bad_count, example_id), E'\n' ORDER BY problem)
  INTO problems
  FROM (
    SELECT 'inventories の item_id が items にない' AS problem, count(*) AS bad_count, min(t.item_id) AS example_id
      FROM inventories AS t WHERE NOT EXISTS (SELECT FROM items AS m WHERE m.id = t.item_id)
    UNION ALL
    SELECT 'inventories の quantity が items の max_stack を超える', count(*), min(t.item_id)
      FROM inventories AS t JOIN items AS m ON m.id = t.item_id WHERE t.quantity > m.max_stack
    UNION ALL
    SELECT 'inventories に、重ねられるアイテムの枠が 1 人に 2 つ以上ある', count(*), min(t.item_id)
      FROM (
        SELECT i.item_id FROM inventories AS i JOIN items AS m ON m.id = i.item_id
        WHERE m.max_stack > 1 GROUP BY i.user_id, i.item_id HAVING count(*) > 1
      ) AS t
    UNION ALL
    SELECT 'presents の item_id が items にない', count(*), min(t.item_id)
      FROM presents AS t
      WHERE t.item_id IS NOT NULL AND NOT EXISTS (SELECT FROM items AS m WHERE m.id = t.item_id)
    UNION ALL
    SELECT 'quest_progress の quest_id が quests にない', count(*), min(t.quest_id)
      FROM quest_progress AS t WHERE NOT EXISTS (SELECT FROM quests AS m WHERE m.id = t.quest_id)
    UNION ALL
    SELECT 'ranking_initial_scores の event_id が ranking_events にない', count(*), min(t.event_id)
      FROM ranking_initial_scores AS t
      WHERE NOT EXISTS (SELECT FROM ranking_events AS m WHERE m.event_id = t.event_id)
  ) AS checks
  WHERE bad_count > 0;
  IF problems IS NOT NULL THEN
    RAISE EXCEPTION E'ユーザーの表がマスターと合わない (例は、指しているマスターの ID)\n%', problems;
  END IF;
END
$$
SQL
}

# 1. サーバーが止まっていて、DB に接続できることを確かめる
require_server_stopped

"${psql[@]}" --output=/dev/null -c 'SELECT 1' </dev/null || {
  echo "PostgreSQL に接続できない。just db-up で起動してから、もう一度実行する" >&2
  exit 1
}

# 2. SQL を生成する
scripts/db-gen.sh

# 流す一覧に足し忘れたファイルを、黙って飛ばさない。
# 作り直さない側のファイルは、流さなくてよい
files=("${schemas[@]}" "${data[@]}")
for path in db/schema/*.sql db/generated/*.sql; do
  file="${path#db/}"
  if [[ " ${files[*]} " != *" $file "* && "${file#*/}" != "${kept_schema#*/}" ]]; then
    echo "$path を流す決まりがない。要るなら scripts/db-load.sh の一覧に足し、古いファイルなら消す" >&2
    exit 1
  fi
done

# 3. コンテナから見えるファイルが、手元のものと同じかを確かめる
# 書いた直後は、コンテナから古い内容が見えることがあるので、少し待つ
expected="$(cd db && shasum -a 256 "${files[@]}")"
deadline=$((SECONDS + 10))
while true; do
  actual="$("${in_db[@]}" sh -c 'cd /sql && sha256sum "$@"' sh "${files[@]}" </dev/null)" || true
  if [ "$actual" = "$expected" ]; then
    break
  fi
  if [ "$SECONDS" -ge "$deadline" ]; then
    {
      echo "コンテナから見える SQL が、手元の db/ と違う (<: 手元、>: コンテナ)"
      diff <(echo "$expected") <(echo "$actual") || true
      echo "このディレクトリで just db-down、just db-up の順に実行して DB を起動し直し (データは残る)、もう一度実行する"
    } >&2
    exit 1
  fi
  sleep 1
done

# もう片方の表の名前は、定義のファイルから読む
if [ -n "$kept_schema" ]; then
  tables="$(sed -n 's/^CREATE TABLE \([a-z0-9_]*\) ($/\1/p' "db/$kept_schema" | paste -s -d , -)"
  # 読めない書き方の表を、黙って抜かさない。
  # grep は 1 つもないときに 1 で終わる
  created="$(grep -ciE '^[[:space:]]*CREATE[[:space:]]+([A-Z]+[[:space:]]+)*TABLE([[:space:]]|$)' "db/$kept_schema")" || true
  read_count="$(tr , '\n' <<<"$tables" | wc -l | tr -d ' ')"
  if [ -z "$tables" ] || [ "$read_count" != "$created" ]; then
    echo "db/$kept_schema から、表の名前を読み取れない。行の先頭から CREATE TABLE <名前> ( の形で書く" >&2
    exit 1
  fi
  missing="$("${psql[@]}" -At -c "SELECT t FROM unnest(string_to_array('$tables', ',')) AS t WHERE to_regclass('public.' || t) IS NULL" </dev/null)"
  if [ -n "$missing" ]; then
    echo "$target の投入の前提になる表がない: ${missing//$'\n'/, }" >&2
    echo "just db-load all で、すべての表を入れる" >&2
    exit 1
  fi
fi

# 4. 定義、データ、共有の表への写し、ユーザーの表の検査を流す。
# 1 つのトランザクションにまとめる。
# 続きの番号は、生成した SQL が合わせる
load=(-c "SET LOCAL lock_timeout = '5s'" -c 'SET LOCAL client_min_messages = warning')
for file in "${files[@]}"; do
  load+=(-f "/sql/$file")
done
load+=(-c 'INSERT INTO limited_item_stocks
  (limited_item_id, stock_total, price_paid_gems, sale_starts_at, sale_ends_at, reserved_count, sold_count)
  SELECT id, stock_total, price_paid_gems, sale_starts_at, sale_ends_at, 0, 0 FROM limited_items ORDER BY id')
load+=(-c "INSERT INTO ranking_events (event_id) SELECT id FROM events WHERE type = 'ranking' ORDER BY id")
load+=(-c 'INSERT INTO ranking_scores (event_id, user_id, best_score, achieved_at)
  SELECT event_id, user_id, best_score, achieved_at FROM ranking_initial_scores ORDER BY event_id, user_id')
load+=(-c "$(check_user_tables_sql)")

# 生成と照合の間に、サーバーが起動しているかもしれない
require_server_stopped
"${psql[@]}" --single-transaction --output=/dev/null \
  -v loaded_at="$(date -u +%Y-%m-%dT%H:%M:%SZ)" "${load[@]}" </dev/null || {
  status=$?
  echo "投入に失敗した。SQL の誤りか、マスターとの食い違いなら、すべて取り消されている。接続が切れたときは、確定していることがある" >&2
  if [ "$target" != all ]; then
    echo "「ユーザーの表がマスターと合わない」と出たら、just db-load all ですべての表を作り直す (ユーザーの状態は初期状態に戻る)。戻したくなければ、db/master/ の CSV を直す" >&2
  fi
  echo "原因を直して、もう一度 just db-load $target を実行する" >&2
  exit "$status"
}

# 5. 不要な行を片付け、統計を取る。
# 流さないと、自動の VACUUM が負荷テストに重なり、実行計画も悪くなる。
# 作り直すたびに、表の定義を持つカタログにも不要な行が溜まる。
# そのため、表を絞らず DB 全体に流す
"${psql[@]}" -c "SET lock_timeout = '5s'" -c 'VACUUM (ANALYZE)' </dev/null || {
  status=$?
  echo "データは入ったが、VACUUM (ANALYZE) に失敗した。もう一度 just db-load $target を実行する" >&2
  exit "$status"
}

echo "投入した: $target"
