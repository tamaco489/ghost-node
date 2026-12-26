#!/usr/bin/env bash
# 生成したユーザー 5 万人のデータが、決めた人数と分布になっているかを確かめる。
# DB、管理 API、認証の結果で見る。
# 使い捨ての PostgreSQL とサーバーを、実行ごとに違う名前、ボリューム、
# ポートで動かす。手元のサーバーと DB には触れない。
#   1. データを入れ、人数と、残りのデータの分布を、DB で直接数える
#   2. GET /admin/tokens の全ページが DB の行と同じことを確かめる。
#      重複も欠けもないことを見る
#   3. GET /v1/users/me に、期限内の 100 人と、期限切れの全員のトークンを送る
#   4. 時刻を 1 日進めたときと、2100 年にしたときの、期限内の人数を確かめる
#   5. 期限切れの全員で POST /v1/auth/token/refresh を送る。
#      期限を変えるので、最後に行う
# 合わない値があっても最後まで確かめ、1 つでもあれば 1 で終わる。
# 途中で動かせなくなったときも、0 以外で終わる。
# どちらでも、ここで作ったコンテナ、ネットワーク、ボリューム、イメージを消す。
# 記録 (summary.md と生の値) は tmp/logs/verify-user-data/<日時>/ に残す。
# SQL の生成は手元の Go で動き、just db-load と同じ db/generated/ に書く。
# just/verify.just の verify-user-data から呼ぶ。
# 使い方: scripts/verify-user-data.sh
set -euo pipefail

readonly page_size=10000
# データの全ページより多い。応答が誤っていても、読み続けないようにする
readonly max_pages=20

# 測った条件を記録する。$1: 項目、$2: 値。
# 値を得るコマンドが失敗しても止まらないので、空なら不合格にする
condition() {
  if [ -z "$2" ]; then
    echo "条件: $1 を得られない" >> "$dir/failures.txt"
  fi
  echo "| $1 | $2 |" >> "$dir/conditions.md"
}

# 確かめる項目の見出しを出す。$1: 見出し、$2: 値を得るコマンド
begin() {
  section="$1"
  {
    printf '\n### %s\n\n' "$1"
    printf '始めた日時: %s\n\n' "$(date '+%Y-%m-%d %H:%M:%S %z')"
    # shellcheck disable=SC2016 # ` は Markdown のコードブロック
    printf '```sh\n%s\n```\n\n' "$2"
    printf '| 確かめること | 期待した値 | 実際の値 | 判定 |\n| --- | --- | --- | --- |\n'
  } | tee -a "$dir/results.md"
}

# 標準入力の「項目、下限、上限、実際の値」(タブ区切り) を判定する。
# 下限と上限が同じなら、その値だけを合格にする
record() {
  awk -F '\t' -v section="$section" -v failures="$dir/failures.txt" '
    {
      if ($2 == $3) { expected = $2; ok = ($4 "" == $2 "") }
      else { expected = $2 "〜" $3; ok = ($4 != "" && $4 + 0 >= $2 + 0 && $4 + 0 <= $3 + 0) }
      if (NF != 4) ok = 0
      printf "| %s | %s | %s | %s |\n", $1, expected, $4, (ok ? "合格" : "不合格")
      if (!ok) printf "%s: %s: 期待 %s、実際 %s\n", section, $1, expected, $4 >> failures
    }
    END { if (NR == 0) printf "%s: 比べる値を得られない\n", section >> failures }' | tee -a "$dir/results.md"
}

# $1: 項目、$2: 期待した値、$3: 実際の値
check() {
  printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$2" "$3" | record
}

# SQL $1 の結果を、見出しなしのタブ区切りで出す
query() {
  docker compose exec -T db psql --no-psqlrc --quiet -v ON_ERROR_STOP=1 \
    -h 127.0.0.1 -U ghost_node -d ghost_node -At -F $'\t' -c "$1" < /dev/null
}

# 標準入力の行を、使い捨ての DB の一時的な表 input に入れる。
# SQL $3 の結果を query と同じ形で出す。$1: 列の定義、$2: 読む列。
# JSON を、道具を足さずに読むために使う。行はタブ区切り。
# JSON では制御文字が \u で書かれる。
# そのため、本文の中に、タブと引用符の代わりの文字は出ない
query_input() {
  docker compose exec -T db psql --no-psqlrc --quiet -v ON_ERROR_STOP=1 \
    -h 127.0.0.1 -U ghost_node -d ghost_node -At -F $'\t' \
    -c "CREATE TEMPORARY TABLE input (n bigint GENERATED ALWAYS AS IDENTITY, $1)" \
    -c "\\copy input ($2) FROM pstdin WITH (FORMAT csv, DELIMITER E'\\t', QUOTE E'\\x02')" \
    -c "$3"
}

request() {
  curl --disable --silent --show-error --noproxy '*' --max-time 30 "$@"
}

count_lines() {
  awk 'END { print NR }' "$1"
}

# $1 と $2 で違う行の数を出す。違いは $3 に残す
count_differences() {
  local status=0
  diff "$1" "$2" > "$3" || status=$?
  # 1 は違いがあること、2 以上は比べられなかったことを表す
  if [ "$status" -gt 1 ]; then
    return "$status"
  fi
  awk '/^[<>]/ { n++ } END { print n + 0 }' "$3"
}

# 期限の条件 $1 に合うユーザーの行を、fetch_tokens と同じ形で $2 に残す
dump_tokens() {
  query "SELECT id,
    to_char(access_token_expires_at AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"'),
    to_char(refresh_token_expires_at AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"'),
    'ok'
    FROM users WHERE $1 ORDER BY id" > "$2"
}

# GET /admin/tokens の status が $1 の全ページを、空のページまで読む。
# $2.tsv に「番号、アクセストークンの期限、リフレッシュトークンの期限、
# トークンが番号と合うか」を残す。
# ページごとの total_count は $2.totals.txt に残す。トークンの値は残さない
fetch_tokens() {
  local page rows
  : > "$2.tsv"
  : > "$2.totals.txt"
  for ((page = 1; page <= max_pages; page++)); do
    request --fail "http://$admin_address/admin/tokens?status=$1&page_size=$page_size&page=$page" |
      query_input 'body jsonb' body "
        SELECT 'total', body #>> '{pagination,total_count}', '', '' FROM input
        UNION ALL
        (SELECT token ->> 'user_id', token ->> 'access_token_expires_at', token ->> 'refresh_token_expires_at',
          CASE WHEN token ->> 'access_token' = 'user-' || (token ->> 'user_id')
            AND token ->> 'refresh_token' = 'refresh-' || (token ->> 'user_id') THEN 'ok' ELSE 'ng' END
        FROM input, jsonb_array_elements(body -> 'data') WITH ORDINALITY AS tokens (token, position)
        ORDER BY position)" > "$dir/page.tsv"
    awk -F '\t' '$1 == "total" { print $2 }' "$dir/page.tsv" >> "$2.totals.txt"
    awk -F '\t' '$1 != "total"' "$dir/page.tsv" >> "$2.tsv"
    rows="$(count_lines "$dir/page.tsv")"
    if [ "$rows" -le 1 ]; then
      rm -f "$dir/page.tsv"
      return
    fi
  done
  echo "GET /admin/tokens?status=$1 が、$max_pages ページを超えても終わらない" >&2
  exit 1
}

# fetch_tokens で読んだ $2 の件数を、$3 人と比べる。$1: 項目の名前
check_token_counts() {
  local total unique
  # ページによって違えば、値が並んで出る
  total="$(LC_ALL=C sort -u "$2.totals.txt" | paste -s -d , -)"
  unique="$(cut -f 1 "$2.tsv" | LC_ALL=C sort -u | awk 'END { print NR }')"
  check "$1 の total_count (全ページ)" "$3" "$total"
  check "$1 の全ページの行の数" "$3" "$(count_lines "$2.tsv")"
  check "$1 の全ページの、重複を除いた人数" "$3" "$unique"
}

# 標準入力のユーザーの番号ごとに、GET /v1/users/me を送る curl の設定を出す
profile_config() {
  awk -v address="$load_address" '
    NR > 1 { print "next" }
    {
      printf "url = \"http://%s/v1/users/me\"\n", address
      printf "header = \"Authorization: Bearer user-%s\"\n", $1
      printf "noproxy = \"*\"\nmax-time = 30\nwrite-out = \"\\t%%{http_code}\\t%s\\n\"\n", $1
    }'
}

# 標準入力のユーザーの番号ごとに、curl の設定を出す。
# 送る先は POST /v1/auth/token/refresh
refresh_config() {
  awk -v address="$load_address" '
    NR > 1 { print "next" }
    {
      printf "url = \"http://%s/v1/auth/token/refresh\"\n", address
      printf "header = \"Content-Type: application/json\"\n"
      printf "data = \"{\\\"refresh_token\\\":\\\"refresh-%s\\\"}\"\n", $1
      printf "noproxy = \"*\"\nmax-time = 30\nwrite-out = \"\\t%%{http_code}\\t%s\\n\"\n", $1
    }'
}

# 標準入力の curl の設定にあるリクエストを、1 つのプロセスで順に送る。
# 「番号、ステータス、エラーの code、本文の id」を $1 に残す。
# code と id は、なければ - にする。
# 1 つの接続を使い回すので、1 件ずつ起動するより速い。
# 設定にはトークンが入るので、ファイルに書かずに渡す
send_all() {
  curl --disable --silent --show-error --fail-early --config - |
    query_input 'body text, status text, id text' 'body, status, id' "
      SELECT id, status, COALESCE(json #>> '{error,code}', '-'), COALESCE(json ->> 'id', '-')
      FROM (SELECT n, id, status, CASE WHEN body IS JSON THEN body::jsonb END AS json FROM input) AS responses
      ORDER BY n" > "$1"
}

# send_all の結果 $1 のうち、ステータスが $2 で、code が $3 の行の番号を出す
ids_with() {
  awk -F '\t' -v status="$2" -v code="$3" '$2 == status && $3 == code { print $1 }' "$1"
}

set_clock() {
  request --fail --output /dev/null --request PUT --data "$1" "http://$admin_address/admin/clock"
}

# 使い捨ての DB にデータを入れる。裏で動かし、続けて wait で待つ
start_load() {
  # プロセスのグループを分け、Ctrl-C を直接届かせない。
  # SQL を生成する Go が途中で止まると、db/generated/ に一時ファイルが残る。
  # 止めるのは cleanup が行う
  set -m
  (
    # 渡し漏れると、手元の DB の表を作り直してしまう。
    # db-load.sh と同じ指定で見える DB が、ここで起動したものかを見る。
    # 違えば、投入しない
    if ! target="$(docker compose ps --quiet db)" || [ -z "$target" ] ||
      ! owner="$(docker inspect --format '{{index .Config.Labels "com.docker.compose.project"}}' "$target")" ||
      [ "$owner" != "$project" ]; then
      echo "投入先が、ここで起動した DB ではない" >&2
      exit 1
    fi
    exec scripts/db-load.sh all > "$dir/db-load.log" 2>&1
  ) &
  load=$!
  set +m
}

# サーバーを空いているポートで起動し、応答するまで待つ。
# up は compose.yaml の固定のポートを開くので、使わない
start_server() {
  local deadline running
  docker compose run --detach --no-deps --name "$server" \
    --publish 127.0.0.1::18080 --publish 127.0.0.1::19090 server > /dev/null
  load_address="$(docker port "$server" 18080/tcp)"
  admin_address="$(docker port "$server" 19090/tcp)"
  deadline=$((SECONDS + 30))
  until request --fail --output /dev/null "http://$load_address/v1/health" 2> /dev/null; do
    running="$(docker inspect --format '{{.State.Running}}' "$server")"
    if [ "$running" != true ] || [ "$SECONDS" -ge "$deadline" ]; then
      echo "サーバーが起動の途中で止まったか、30 秒以内に GET /v1/health に 200 を返さない" >&2
      exit 1
    fi
    sleep 0.2
  done
}

# 決まった値と範囲を数える SQL。「項目、下限、上限、実際の値」を出す
exact_sql() {
  cat << 'SQL'
WITH per_user AS (
  SELECT u.id, coalesce(h.n, 0) AS histories, coalesce(i.n, 0) AS inventories,
    coalesce(p.n, 0) AS presents, coalesce(p.usable, 0) AS usable_presents, coalesce(f.n, 0) AS friends
  FROM users AS u
  LEFT JOIN (SELECT user_id, count(*) AS n FROM histories GROUP BY user_id) AS h ON h.user_id = u.id
  LEFT JOIN (SELECT user_id, count(*) AS n FROM inventories GROUP BY user_id) AS i ON i.user_id = u.id
  LEFT JOIN (
    SELECT user_id, count(*) AS n,
      count(*) FILTER (WHERE expires_at IS NULL OR expires_at > '2026-12-01T00:00:00Z') AS usable
    FROM presents GROUP BY user_id
  ) AS p ON p.user_id = u.id
  LEFT JOIN (SELECT user_id, count(*) AS n FROM friendships GROUP BY user_id) AS f ON f.user_id = u.id
), user_days AS (
  SELECT count(u.id) AS n
  FROM generate_series(date '2026-01-01', date '2026-11-30', interval '1 day') AS d
  LEFT JOIN users AS u ON (u.created_at AT TIME ZONE 'UTC')::date = d::date
  GROUP BY d
), present_counts AS (
  SELECT count(*) AS total,
    count(*) FILTER (WHERE expires_at = '2026-12-01T00:00:00Z') AS expired,
    count(*) FILTER (WHERE expires_at IS NULL) AS endless,
    count(*) FILTER (WHERE expires_at NOT IN ('2026-12-01T00:00:00Z', '2099-12-31T23:59:59Z')) AS other,
    count(*) FILTER (WHERE received_at IS NOT NULL) AS received
  FROM presents
)
SELECT name, low, coalesce(high, low), actual FROM (VALUES
  ('番号が 1〜50000 で、名前が番号と合う人', '50000', NULL,
    (SELECT count(*)::text FROM users WHERE id BETWEEN 1 AND 50000 AND name = 'player' || lpad(id::text, 5, '0'))),
  ('レベルが 1〜20 の人', '25000', NULL, (SELECT count(*)::text FROM users WHERE level BETWEEN 1 AND 20)),
  ('レベルが 21〜100 の人', '25000', NULL, (SELECT count(*)::text FROM users WHERE level BETWEEN 21 AND 100)),
  ('1 日に作成された人数の最少 (2026-01-01〜11-30)', '90', '210', (SELECT min(n)::text FROM user_days)),
  ('1 日に作成された人数の最多 (2026-01-01〜11-30)', '90', '210', (SELECT max(n)::text FROM user_days)),
  ('wallets に行がある人', '50000', NULL,
    (SELECT count(*)::text FROM users AS u JOIN wallets AS w ON w.user_id = u.id)),
  ('wallets の行', '50000', NULL, (SELECT count(*)::text FROM wallets)),
  ('有償ジェムが 0 の人', '10000', NULL, (SELECT count(*)::text FROM wallets WHERE paid_gems = 0)),
  ('staminas に行がある人', '50000', NULL,
    (SELECT count(*)::text FROM users AS u JOIN staminas AS s ON s.user_id = u.id)),
  ('staminas の行', '50000', NULL, (SELECT count(*)::text FROM staminas)),
  ('スタミナが 100 の人', '45000', NULL, (SELECT count(*)::text FROM staminas WHERE current = 100)),
  ('スタミナが 101〜200 の人', '5000', NULL,
    (SELECT count(*)::text FROM staminas WHERE current BETWEEN 101 AND 200)),
  ('login_bonuses に行がある人', '50000', NULL,
    (SELECT count(*)::text FROM users AS u JOIN login_bonuses AS l ON l.user_id = u.id)),
  ('ログインボーナスを受け取ったことがない行', '50000', NULL,
    (SELECT count(*)::text FROM login_bonuses WHERE last_date IS NULL AND consecutive_days = 0)),
  ('所持品が 1000 枠以上の人の番号', '41,42,43', NULL,
    (SELECT string_agg(id::text, ',' ORDER BY id) FROM per_user WHERE inventories >= 1000)),
  ('所持品がちょうど 1200 枠の人', '3', NULL, (SELECT count(*)::text FROM per_user WHERE inventories = 1200)),
  ('だれも持っていないアイテム', '0', NULL,
    (SELECT count(*)::text FROM items AS m
      WHERE NOT EXISTS (SELECT FROM inventories AS i WHERE i.item_id = m.id))),
  ('プレゼントが 100 件を超える人の番号', '61,62,63', NULL,
    (SELECT string_agg(id::text, ',' ORDER BY id) FROM per_user WHERE presents > 100)),
  ('プレゼントがちょうど 150 件の人', '3', NULL, (SELECT count(*)::text FROM per_user WHERE presents = 150)),
  ('61〜63 番の、期限切れでないプレゼントの最少', '101', '150',
    (SELECT min(usable_presents)::text FROM per_user WHERE id BETWEEN 61 AND 63)),
  ('期限切れのプレゼント (4.8〜5.2%)', (SELECT (total * 48 / 1000)::text FROM present_counts),
    (SELECT (total * 52 / 1000)::text FROM present_counts), (SELECT expired::text FROM present_counts)),
  ('期限なしのプレゼント (46〜49%)', (SELECT (total * 46 / 100)::text FROM present_counts),
    (SELECT (total * 49 / 100)::text FROM present_counts), (SELECT endless::text FROM present_counts)),
  ('期限が 2026-12-01 でも 2099 年の終わりでもないプレゼント', '0', NULL, (SELECT other::text FROM present_counts)),
  ('受け取り済みのプレゼント', '0', NULL, (SELECT received::text FROM present_counts)),
  ('進行中のクエストがある人', '5000', NULL, (SELECT count(*)::text FROM quest_progress)),
  ('履歴が 2000 件以上の人の番号', '21,22,23', NULL,
    (SELECT string_agg(id::text, ',' ORDER BY id) FROM per_user WHERE histories >= 2000)),
  ('履歴がちょうど 2000 件の人', '3', NULL, (SELECT count(*)::text FROM per_user WHERE histories = 2000)),
  ('フレンドが 50 人の人の番号', '1', NULL,
    (SELECT string_agg(id::text, ',' ORDER BY id) FROM per_user WHERE friends = 50)),
  ('フレンドが 20 人を超える人', '1', NULL, (SELECT count(*)::text FROM per_user WHERE friends > 20)),
  ('逆の向きの行がないフレンドの関係', '0', NULL,
    (SELECT count(*)::text FROM friendships AS f WHERE NOT EXISTS (
      SELECT FROM friendships AS r WHERE r.user_id = f.friend_user_id AND r.friend_user_id = f.user_id))),
  ('1〜1000 番どうしのフレンドの関係', '0', NULL,
    (SELECT count(*)::text FROM friendships WHERE user_id <= 1000 AND friend_user_id <= 1000)),
  ('フレンド申請', '0', NULL, (SELECT count(*)::text FROM friend_requests)),
  ('ランキングの初期の参加者', '18240', NULL,
    (SELECT count(*)::text FROM ranking_initial_scores WHERE event_id = 1)),
  ('イベント 1 以外の初期のスコア', '0', NULL,
    (SELECT count(*)::text FROM ranking_initial_scores WHERE event_id <> 1)),
  ('ランキングの今のスコアの行', '18240', NULL, (SELECT count(*)::text FROM ranking_scores)),
  ('初期のスコアと同じ行が、今のスコアにない行', '0', NULL,
    (SELECT count(*)::text FROM (TABLE ranking_initial_scores EXCEPT TABLE ranking_scores) AS d)),
  ('users にいない人を指す行', '0', NULL,
    (SELECT count(*)::text FROM (
      SELECT user_id FROM inventories UNION SELECT user_id FROM presents UNION SELECT user_id FROM histories
      UNION SELECT user_id FROM quest_progress UNION SELECT user_id FROM friendships
      UNION SELECT user_id FROM ranking_initial_scores
      EXCEPT SELECT id FROM users) AS d))
) AS checks (name, low, high, actual)
SQL
}

# 値が一様に散らばるかを数える SQL。
# 範囲のすべての値の件数が、平均の 3/4〜5/4 に入るかを見る。
# 幅の広い値は、10 個の帯に分けて数える
uniform_sql() {
  cat << 'SQL'
CREATE FUNCTION pg_temp.band(v bigint, low bigint, high bigint) RETURNS bigint LANGUAGE sql IMMUTABLE
  AS 'SELECT CASE WHEN v BETWEEN low AND high THEN (v - low) * 10 / (high - low + 1) ELSE -1 END';
CREATE FUNCTION pg_temp.month_of_2026(t timestamptz) RETURNS bigint LANGUAGE sql STABLE
  AS $$SELECT ((extract(year FROM t AT TIME ZONE 'UTC') - 2026) * 12 + extract(month FROM t AT TIME ZONE 'UTC'))::bigint$$;
WITH bins (ord, name, low, high, value, n) AS (
  SELECT 1, 'レベル (低い半分)', 1, 20, level, count(*) FROM users WHERE level <= 20 GROUP BY level
  UNION ALL
  SELECT 2, 'レベル (高い半分)', 21, 100, level, count(*) FROM users WHERE level > 20 GROUP BY level
  UNION ALL
  SELECT 3, '有償ジェム (0 を除く。3000〜30000)', 0, 9, pg_temp.band(paid_gems, 3000, 30000), count(*)
    FROM wallets WHERE paid_gems <> 0 GROUP BY 5
  UNION ALL
  SELECT 4, '無償ジェム (0〜10000)', 0, 9, pg_temp.band(free_gems, 0, 10000), count(*) FROM wallets GROUP BY 5
  UNION ALL
  SELECT 5, 'コイン (1000〜1000000)', 0, 9, pg_temp.band(coins, 1000, 1000000), count(*) FROM wallets GROUP BY 5
  UNION ALL
  SELECT 6, 'スタミナ (100 を除く。101〜200)', 0, 9, pg_temp.band(current, 101, 200), count(*)
    FROM staminas WHERE current <> 100 GROUP BY 5
  UNION ALL
  SELECT 7, 'スタミナの更新の月', 1, 11, pg_temp.month_of_2026(updated_at), count(*) FROM staminas GROUP BY 5
  UNION ALL
  SELECT 8, '所持品の枠の数 (41〜43 番を除く)', 10, 100, t.n, count(*) FROM (
    SELECT u.id, count(i.item_uid) AS n FROM users AS u LEFT JOIN inventories AS i ON i.user_id = u.id
    WHERE u.id NOT BETWEEN 41 AND 43 GROUP BY u.id) AS t GROUP BY t.n
  UNION ALL
  SELECT 9, '所持品の取得の月', 1, 11, pg_temp.month_of_2026(acquired_at), count(*) FROM inventories GROUP BY 5
  UNION ALL
  SELECT 10, 'プレゼントの件数 (61〜63 番を除く)', 0, 20, t.n, count(*) FROM (
    SELECT u.id, count(p.id) AS n FROM users AS u LEFT JOIN presents AS p ON p.user_id = u.id
    WHERE u.id NOT BETWEEN 61 AND 63 GROUP BY u.id) AS t GROUP BY t.n
  UNION ALL
  SELECT 11, 'プレゼントの作成の月', 1, 11, pg_temp.month_of_2026(created_at), count(*) FROM presents GROUP BY 5
  UNION ALL
  SELECT 12, 'クエスト (番号の順)', 1, (SELECT count(*) FROM quests), q.place, count(*)
    FROM quest_progress AS t
    JOIN (SELECT id, row_number() OVER (ORDER BY id) AS place FROM quests) AS q ON q.id = t.quest_id
    GROUP BY q.place
  UNION ALL
  SELECT 13, 'クエストの開始の月', 1, 11, pg_temp.month_of_2026(started_at), count(*) FROM quest_progress GROUP BY 5
  UNION ALL
  SELECT 14, '履歴の件数 (21〜23 番を除く)', 0, 50, t.n, count(*) FROM (
    SELECT u.id, count(h.id) AS n FROM users AS u LEFT JOIN histories AS h ON h.user_id = u.id
    WHERE u.id NOT BETWEEN 21 AND 23 GROUP BY u.id) AS t GROUP BY t.n
  UNION ALL
  SELECT 15, '履歴の作成の月', 1, 11, pg_temp.month_of_2026(created_at), count(*) FROM histories GROUP BY 5
  UNION ALL
  SELECT 16, 'フレンドの人数 (1 番を除く)', 0, 20, t.n, count(*) FROM (
    SELECT u.id, count(f.user_id) AS n FROM users AS u LEFT JOIN friendships AS f ON f.user_id = u.id
    WHERE u.id <> 1 GROUP BY u.id) AS t GROUP BY t.n
  UNION ALL
  SELECT 17, 'ランキングの初期のスコア (0〜1000000)', 0, 9, pg_temp.band(best_score, 0, 1000000), count(*)
    FROM ranking_initial_scores GROUP BY 5
  UNION ALL
  SELECT 18, 'ランキングの達成の月', 1, 11, pg_temp.month_of_2026(achieved_at), count(*)
    FROM ranking_initial_scores GROUP BY 5
), totals AS (
  SELECT ord, name, low, high, sum(n)::bigint / (high - low + 1) AS mean,
    coalesce(sum(n) FILTER (WHERE value NOT BETWEEN low AND high), 0) AS outside
  FROM bins GROUP BY ord, name, low, high
), spreads AS (
  SELECT t.ord, t.name, t.mean, t.outside, min(coalesce(b.n, 0)) AS fewest, max(coalesce(b.n, 0)) AS most
  FROM totals AS t
  CROSS JOIN LATERAL generate_series(t.low, t.high) AS v
  LEFT JOIN bins AS b ON b.ord = t.ord AND b.value = v
  GROUP BY t.ord, t.name, t.mean, t.outside
)
SELECT s.name || ': ' || c.label, c.low, c.high, c.actual
FROM spreads AS s
CROSS JOIN LATERAL (VALUES
  (1, '範囲の外の件数', 0, 0, s.outside),
  (2, '最少の値の件数', s.mean * 3 / 4, s.mean * 5 / 4, s.fewest),
  (3, '最多の値の件数', s.mean * 3 / 4, s.mean * 5 / 4, s.most)
) AS c (ord, label, low, high, actual)
ORDER BY s.ord, c.ord
SQL
}

# 種類ごとの件数の割合を数える SQL
share_sql() {
  cat << 'SQL'
SELECT '履歴の種類 ' || k || ' (24〜26%)', t.total * 24 / 100, t.total * 26 / 100,
  (SELECT count(*) FROM histories WHERE type = k)
FROM unnest(ARRAY['gacha', 'paid_currency_purchase', 'limited_item_purchase', 'synthesis']) AS k,
  (SELECT count(*) AS total FROM histories) AS t
UNION ALL
SELECT 'プレゼントの報酬 ' || k || ' (32〜35%)', t.total * 32 / 100, t.total * 35 / 100,
  (SELECT count(*) FROM presents WHERE reward_type = k)
FROM unnest(ARRAY['item', 'free_gems', 'coins']) AS k, (SELECT count(*) AS total FROM presents) AS t
SQL
}

# トークンの期限の人数を数える SQL
token_sql() {
  cat << 'SQL'
WITH bands AS (
  SELECT (id - 1) / 1000 AS band, count(*) FILTER (WHERE access_token_expires_at <= now()) AS n
  FROM users WHERE id > 1000 GROUP BY 1
), t AS (
  SELECT count(*) AS total,
    count(*) FILTER (WHERE access_token_expires_at > now()) AS valid,
    count(*) FILTER (WHERE access_token_expires_at <= now()) AS expired,
    count(*) FILTER (WHERE access_token_expires_at <= now() AND refresh_token_expires_at <= now()) AS both_expired,
    count(*) FILTER (WHERE access_token_expires_at <= now() AND refresh_token_expires_at > now()) AS refreshable,
    count(*) FILTER (WHERE access_token_expires_at > now() AND refresh_token_expires_at <= now()) AS refresh_only,
    count(*) FILTER (WHERE id <= 1000 AND access_token_expires_at > now()) AS reserved_valid,
    count(*) FILTER (WHERE access_token_expires_at NOT IN ('2026-12-01T00:00:00Z', '2099-12-31T23:59:59Z')
      OR refresh_token_expires_at NOT IN ('2026-12-01T00:00:00Z', '2099-12-31T23:59:59Z')) AS other
  FROM users
)
SELECT c.name, c.low, c.high, c.actual FROM t CROSS JOIN LATERAL (VALUES
  ('全体', 50000, 50000, t.total),
  ('期限内', 47500, 47500, t.valid),
  ('期限切れ', 2500, 2500, t.expired),
  ('期限切れのうち、リフレッシュトークンも切れている', 2000, 2000, t.both_expired),
  ('期限切れのうち、更新できる', 500, 500, t.refreshable),
  ('リフレッシュトークンだけが切れている', 0, 0, t.refresh_only),
  ('期限が 2026-12-01 でも 2099 年の終わりでもない', 0, 0, t.other),
  ('1〜1000 番のうち、期限内', 1000, 1000, t.reserved_valid),
  ('1001 番からの 1000 人ごとの区間', 49, 49, (SELECT count(*) FROM bands)),
  ('1 区間の期限切れの最少', 30, 72, (SELECT min(n) FROM bands)),
  ('1 区間の期限切れの最多', 30, 72, (SELECT max(n) FROM bands))
) AS c (name, low, high, actual)
SQL
}

# SQL の関数 $1 の内容を記録に残し、その結果を判定する。$2: 見出し
check_sql() {
  local sql
  sql="$("$1")"
  echo "$sql" > "$dir/$1.sql"
  begin "$2" "psql -c \"\$(cat $dir/$1.sql)\""
  query "$sql" > "$dir/$1.tsv"
  record < "$dir/$1.tsv"
}

write_conditions() {
  local changes engine cpus memory
  engine="$(docker version --format '{{.Server.Version}}')"
  cpus="$(docker info --format '{{.NCPU}}')"
  memory="$(docker info --format '{{.MemTotal}}' | awk '{ printf "%.1f GiB", $1 / 1024 ^ 3 }')"
  changes="$(git status --porcelain | awk '{ printf "%s%s", (NR > 1 ? "、" : ""), $NF }')"
  condition マシン "$(uname -sm)"
  condition Docker "Engine ${engine}、CPU ${cpus}、メモリ $memory"
  condition curl "$(curl --version | awk 'NR == 1 { print $2 }')"
  condition "作業ツリーの HEAD" "$(git rev-parse HEAD)"
  condition "作業ツリーの変更" "${changes:-なし}"
}

# まとめを書く。$1: 判定
write_summary() {
  printf '# ユーザーのデータの人数と分布\n\n## 判定\n\n%s\n' "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  # shellcheck disable=SC2016 # ` は Markdown のコード
  printf '\n## 条件\n\nコマンド: `scripts/verify-user-data.sh`\n\n| 項目 | 値 |\n| --- | --- |\n'
  cat "$dir/conditions.md"
  printf '\n## 比べた値\n'
  cat "$dir/results.md"
}

# 片付けの途中で、画面に 1 行出す。出せなくても続ける。
# 出せなかった行は bash に残り、次に書くファイルに混ざる。
# サブシェルで出して、これを防ぐ
show() {
  (echo "$1" 2> /dev/null) || true
}

# 判定を出す。上にあるものほど優先する。$1: 終了コード
decide_verdict() {
  if [ "$finished" = false ]; then
    echo "途中で終わった (終了コード $1)。確かめていない項目がある"
    return
  fi
  if [ -s "$dir/failures.txt" ]; then
    echo 不合格
    return
  fi
  echo 合格
}

cleanup() {
  local status=$? verdict pid left down_status=0 removed=true
  # 片付けの途中で止められると、残りが消えない。
  # 出力を tee に渡していると、Ctrl-C で tee も終わる。
  # すると、画面に出すだけで SIGPIPE が届くので、これも無視する
  trap '' INT TERM PIPE
  # 止まる前に出せなかった行が、bash に残っていることがある。
  # 次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null
  # 端末を閉じたときなど、途中で終わっても、終了コードが 0 のことがある
  if [ "$finished" = false ] && [ "$status" -eq 0 ]; then
    status=1
  fi

  # 途中で止めたときは、投入がまだ動いている。
  # SQL を生成する Go には送らず、書き終えさせる
  for pid in $(jobs -pr); do
    pkill -TERM -P "$pid" || true
    kill -TERM "$pid" 2> /dev/null || true
    wait "$pid" || true
  done
  rm -f "$dir/page.tsv"

  # 値が合わないだけのときと、途中で止めたときは出さない
  # 出力はファイルに向ける。
  # docker は、画面に書けないと、SIGPIPE を無視していても途中で終わる
  # DOC: https://pkg.go.dev/os/signal#hdr-SIGPIPE
  if [ "$finished" = false ] && [ "$status" -ne 0 ] && [ "$status" -ne 130 ] && [ "$status" -ne 143 ]; then
    show "サーバーと DB のログ:" >&2
    docker logs "$server" > "$dir/server.log" 2>&1 || true
    docker compose logs --no-color --no-log-prefix db > "$dir/db.log" 2>&1 || true
    cat "$dir/server.log" "$dir/db.log" >&2 2> /dev/null || true
  fi

  # --rmi local: compose.yaml に名前のないイメージだけを消す。
  # このプロジェクトのサーバーが当たる
  # --remove-orphans: 付けないと、docker compose run で起動したサーバーが残る
  # docker は INT を自分で受ける。
  # ここで無視しても、もう一度 Ctrl-C を押すと途中で終わる。
  # プロセスのグループを分け、届かせない
  set -m
  docker compose down --volumes --remove-orphans --rmi local --timeout 0 > "$dir/down.log" 2>&1 < /dev/null &
  set +m
  wait "$!" || down_status=$?
  # コンテナが残っていても、docker compose down は 0 で終わることがある
  left="$(docker ps --all --quiet --filter "label=com.docker.compose.project=$project" 2>> "$dir/down.log")" ||
    down_status=$?
  cat "$dir/down.log" >&2 2> /dev/null || true
  if [ "$down_status" -ne 0 ] || [ -n "$left" ]; then
    show "片付けに失敗した。$project で始まる名前のコンテナ、ボリューム、イメージが残っているかもしれない" >&2
    removed=false
    [ "$status" -ne 0 ] || status=1
  fi

  verdict="$(decide_verdict "$status")"
  if [ "$removed" = false ]; then
    verdict="$verdict (片付けに失敗した)"
  fi
  condition 終わった日時 "$(date '+%Y-%m-%d %H:%M:%S %z')"
  condition かかった時間 "$SECONDS 秒"
  write_summary "$verdict" > "$dir/summary.md"
  show ""
  show "判定: $verdict"
  if [ -s "$dir/failures.txt" ]; then
    cat "$dir/failures.txt" >&2 2> /dev/null || true
  fi
  show "記録: $dir/summary.md"
  exit "$status"
}

# 使い捨ての DB を起動し、データを入れる
start_db() {
  local status
  echo "使い捨ての DB を起動し、データを入れる (ログ: $dir/db-load.log)"
  scripts/db-up.sh
  start_load
  wait "$load" || {
    status=$?
    tail -n 30 "$dir/db-load.log" >&2
    echo "使い捨ての DB への投入に失敗した。上に just db-load や just db-up の案内があっても、手元の DB 向けなので従わない" >&2
    exit "$status"
  }
  condition "DB を起動し、投入を終えるまで" "$SECONDS 秒"
  condition "投入した users.sql の SHA-256" "$(shasum -a 256 db/generated/users.sql | cut -d ' ' -f 1)"
  condition "マスターのバージョンと投入の日時" "$(query "SELECT version || '、' || loaded_at FROM master_meta")"
  condition PostgreSQL "$(query 'SHOW server_version')"
}

# 1. DB を直接数える
verify_database() {
  check_sql token_sql "DB: トークンの期限の人数"
  check_sql exact_sql "DB: ほかのデータの人数と件数"
  check_sql uniform_sql "DB: 値の散らばり (どの値も平均の 3/4〜5/4)"
  check_sql share_sql "DB: 種類の割合"
  condition "DB で数え終えるまで" "$SECONDS 秒"
}

# サーバーをビルドして起動する
start_built_server() {
  local status
  echo
  echo "サーバーをビルドして起動する (ログ: $dir/build.log)"
  docker compose build server > "$dir/build.log" 2>&1 || {
    status=$?
    tail -n 30 "$dir/build.log" >&2
    exit "$status"
  }
  start_server
  condition "サーバーのイメージ" "$(docker inspect --format '{{.Image}}' "$server")"
  condition "サーバーが応答するまで" "$SECONDS 秒"
}

# 2. 管理 API と DB を比べる。
#    続きの確認が、ここで残す db-*.tsv と api-valid.tsv を使う
verify_tokens() {
  local entry name differences
  begin "管理 API: 全ページと DB の一致" \
    "curl 'http://$admin_address/admin/tokens?status=<all|valid|expired>&page_size=$page_size&page=<1 から、空になるまで>'"
  dump_tokens true "$dir/db-all.tsv"
  dump_tokens 'access_token_expires_at > now()' "$dir/db-valid.tsv"
  dump_tokens 'access_token_expires_at <= now()' "$dir/db-expired.tsv"
  for entry in all:50000 valid:47500 expired:2500; do
    name="${entry%%:*}"
    fetch_tokens "$name" "$dir/api-$name"
    check_token_counts "$name" "$dir/api-$name" "${entry#*:}"
    differences="$(count_differences "$dir/db-$name.tsv" "$dir/api-$name.tsv" "$dir/diff-$name.txt")"
    check "$name の、DB と違う行 (番号の順、期限、トークンの形)" 0 "$differences"
  done
}

# 3. 認証の結果。verify_refresh が、ここで残す expired.txt を使う
verify_auth() {
  begin "認証: GET /v1/users/me" \
    "curl --config - # http://$load_address/v1/users/me に、Authorization: Bearer user-<番号> を 1 人に 1 件"
  # 期限内の全体から、同じ間隔で 100 人を選ぶ
  awk 'NR % 475 == 1 && n++ < 100 { print $1 }' "$dir/db-valid.tsv" > "$dir/valid-100.txt"
  cut -f 1 "$dir/db-expired.tsv" > "$dir/expired.txt"
  profile_config < "$dir/valid-100.txt" | send_all "$dir/profile-valid.tsv"
  profile_config < "$dir/expired.txt" | send_all "$dir/profile-expired.tsv"
  check "期限内の人に送った件数" 100 "$(count_lines "$dir/profile-valid.tsv")"
  check "期限内の人の 200 で、本文の id が本人の件数" 100 \
    "$(awk -F '\t' '$2 == 200 && $1 == $4 { n++ } END { print n + 0 }' "$dir/profile-valid.tsv")"
  check "期限切れの人に送った件数" 2500 "$(count_lines "$dir/profile-expired.tsv")"
  check "期限切れの人の 401 (token_expired)" 2500 \
    "$(ids_with "$dir/profile-expired.tsv" 401 token_expired | awk 'END { print NR }')"
}

# 4. 時刻を変える
verify_clock() {
  local differences
  begin "時刻: 1 日進める" \
    "curl -X PUT -d '{\"mode\":\"offset\",\"advance_seconds\":86400}' http://$admin_address/admin/clock"
  set_clock '{"mode":"offset","advance_seconds":86400}'
  fetch_tokens valid "$dir/api-valid-next-day"
  check_token_counts "valid" "$dir/api-valid-next-day" 47500
  differences="$(count_differences "$dir/api-valid.tsv" "$dir/api-valid-next-day.tsv" "$dir/diff-valid-next-day.txt")"
  check "進める前と違う行" 0 "$differences"
  check "DB で数えた、1 日後に期限内の人" 47500 \
    "$(query "SELECT count(*) FROM users WHERE access_token_expires_at > now() + interval '1 day'")"

  begin "時刻: 2100 年にする" \
    "curl -X PUT -d '{\"mode\":\"fixed\",\"now\":\"2100-01-01T00:00:00Z\"}' http://$admin_address/admin/clock"
  set_clock '{"mode":"fixed","now":"2100-01-01T00:00:00Z"}'
  fetch_tokens valid "$dir/api-valid-2100"
  check_token_counts "valid" "$dir/api-valid-2100" 0
  fetch_tokens expired "$dir/api-expired-2100"
  check_token_counts "expired" "$dir/api-expired-2100" 50000
  check "DB で数えた、2100 年に期限内の人" 0 \
    "$(query "SELECT count(*) FROM users WHERE access_token_expires_at > '2100-01-01T00:00:00Z'")"
  set_clock '{"mode":"real"}'
}

# 5. トークンを更新する。期限を変えるので、最後に呼ぶ
verify_refresh() {
  local differences
  begin "更新: POST /v1/auth/token/refresh" \
    "curl --config - # http://$load_address/v1/auth/token/refresh に、期限切れの人の refresh_token を 1 人に 1 件"
  query 'SELECT id FROM users WHERE access_token_expires_at <= now() AND refresh_token_expires_at <= now() ORDER BY id' \
    > "$dir/db-both-expired.txt"
  query 'SELECT id FROM users WHERE access_token_expires_at <= now() AND refresh_token_expires_at > now() ORDER BY id' \
    > "$dir/db-refreshable.txt"
  refresh_config < "$dir/expired.txt" | send_all "$dir/refresh.tsv"
  ids_with "$dir/refresh.tsv" 401 refresh_token_expired > "$dir/refresh-401.txt"
  ids_with "$dir/refresh.tsv" 200 - > "$dir/refresh-200.txt"
  check "送った件数" 2500 "$(count_lines "$dir/refresh.tsv")"
  check "401 (refresh_token_expired)" 2000 "$(count_lines "$dir/refresh-401.txt")"
  check "200" 500 "$(count_lines "$dir/refresh-200.txt")"
  differences="$(count_differences "$dir/db-both-expired.txt" "$dir/refresh-401.txt" "$dir/diff-refresh-401.txt")"
  check "401 の人のうち、DB でリフレッシュトークンも切れている人と違う行" 0 "$differences"
  differences="$(count_differences "$dir/db-refreshable.txt" "$dir/refresh-200.txt" "$dir/diff-refresh-200.txt")"
  check "200 の人のうち、DB で更新できる人と違う行" 0 "$differences"
  check "DB で数えた、期限が今から 24 時間以内に延びた人" 500 \
    "$(query "SELECT count(*) FROM users WHERE access_token_expires_at > now() AND access_token_expires_at <= now() + interval '24 hours'")"
  check "DB で数えた、期限切れのままの人" 2000 \
    "$(query 'SELECT count(*) FROM users WHERE access_token_expires_at <= now()')"
}

main() {
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-user-data.sh" >&2
    exit 1
  fi

  project="ghost-node-verify-$(openssl rand -hex 6)"
  server="$project-server-run"
  # ここから後の docker compose と、scripts/db-*.sh を、
  # すべて使い捨てのプロジェクトに向ける
  export COMPOSE_PROJECT_NAME="$project"
  export COMPOSE_FILE=compose.yaml
  # .env を読ませない
  export COMPOSE_ENV_FILES=/dev/null
  # この実行だけで使い捨てる値。プロセスの一覧に出ないように、環境変数で渡す
  POSTGRES_PASSWORD="$(openssl rand -hex 16)"
  export POSTGRES_PASSWORD

  dir="tmp/logs/verify-user-data/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  # 1 行も書かないことがあるので、先に作る
  touch "$dir/conditions.md" "$dir/results.md" "$dir/failures.txt" "$dir/db-load.log"
  section=""
  finished=false

  trap cleanup EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM

  condition 始めた日時 "$(date '+%Y-%m-%d %H:%M:%S %z')"
  write_conditions
  start_db
  verify_database
  start_built_server
  verify_tokens
  verify_auth
  verify_clock
  verify_refresh

  finished=true
  if [ -s "$dir/failures.txt" ]; then
    exit 1
  fi
}

cd "$(dirname "${BASH_SOURCE[0]}")/.."

# source で読むと、確かめずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
