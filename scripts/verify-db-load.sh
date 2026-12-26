#!/usr/bin/env bash
# データの投入 (scripts/db-load.sh) を繰り返しても、
# DB が同じ状態になるかを確かめる。失敗したときに、元のまま残るかも確かめる。
# 使い捨ての PostgreSQL に、リポジトリの写しから投入する。
# 手元の DB と、作業中のファイルは変えない。
#   1. all を 2 回続けると、すべての表と、生成した SQL が一致する。
#      マスターの投入の日時は変わる
#   2. ユーザーと共有の表を変えたあと、次の 4 つの投入が失敗し、DB が変わらない
#      壊れた CSV、最後の写しで失敗する SQL、進行中のクエストを消したマスター、
#      サーバーの起動中
#   3. master のあと、共有の表は初期状態に戻り、ユーザーの表は変わらない
#   4. users のあと、すべての表が初期状態に戻る
#   5. CSV を 1 文字変えて master を流すと、マスターのバージョンが変わる
# 表は、件数、主キーの順に並べた中身の md5、続きの番号で比べる。
# master_meta の loaded_at は除き、別に見る。
# 見るのは、all の 1 回目と 2 回目で違うかと、失敗した投入の前後で同じか。
# サーバーは、同じサービス名で待つだけのコンテナで代える。
# db-load.sh は、コンテナの状態だけを見るため。
# 投入の時間も測るので、ほかの重い処理を動かさずに流す。
# 時間と SQL の大きさが目安を超えても、不合格にはしない。
# まとめ (summary.md)、投入の出力、比べた値を残す。
# 場所は tmp/logs/verify-db-load/<日時>/。
# 1 つでも合わなければ 1 で終わる。
# 終わったら、ここで作ったコンテナ、ボリューム、写しだけを消す。
# Mac で動かす。just/verify.just の verify-db-load から呼ぶ。
# 使い方: scripts/verify-db-load.sh
set -euo pipefail

# 超えたら、データを減らすことを考える目安
readonly max_load_seconds=60
readonly max_sql_bytes=500000000

compose() {
  # --env-file: .env を読ませない
  docker compose --env-file /dev/null --project-name "$project" \
    --file "$copy/compose.yaml" --file "$work/override.yaml" "$@"
}

query() {
  compose exec -T db psql --no-psqlrc --quiet -v ON_ERROR_STOP=1 -At \
    -h 127.0.0.1 -U ghost_node -d ghost_node "$@" < /dev/null
}

# 確認 $1 の結果を残す。$2: 比べた値、$3: 合わない理由 (空なら合格)
record() {
  local result=合格
  if [ -n "$3" ]; then
    result=不合格
    echo "$1: $3" >> "$dir/failures.txt"
  fi
  echo "| $1 | $2 | $result |" >> "$dir/checks.txt"
  echo "$result: $1 ($2)${3:+: $3}"
}

# 続けても意味がないときに、理由を残して終わる
die() {
  echo "$1" >> "$dir/failures.txt"
  echo "$1" >&2
  exit 1
}

# リポジトリの写しと、写しの DB を使い捨てにする設定を作る
make_copy() {
  local path image
  # git の対象外の .env は、写さない
  git ls-files --cached --others --exclude-standard -- \
    compose.yaml db scripts/db-gen.sh scripts/db-load.sh tools/sqlgen > "$work/files.txt"
  while read -r path; do
    # 消して、まだコミットしていないファイルも一覧に出る
    [ -e "$path" ] || continue
    mkdir -p "$copy/$(dirname "$path")"
    cp -p "$path" "$copy/$path"
  done < "$work/files.txt"
  mkdir -p "$copy/db/generated"

  image="$(docker compose --env-file /dev/null --file "$copy/compose.yaml" config --images db)"
  # サーバーの代わりのコンテナには、すでにある DB のイメージを使う。
  # ポートは開かない
  cat > "$work/override.yaml" << EOF
services:
  server:
    build: !reset null
    image: $image
    command: ["sleep", "infinity"]
    ports: !reset []
    healthcheck: !reset null
EOF
}

# 写しから投入する。$1: 記録の名前、$2: 対象。終了コードを load_status に入れる
# 裏で動かして wait で待つ。前で動かすと、終わるまで trap が動かない
run_load() {
  local seconds load
  echo "投入する: $1 ($2)"
  # プロセスのグループを分け、Ctrl-C を直接届かせない。止めるのは cleanup が行う
  set -m
  (
    export COMPOSE_PROJECT_NAME="$project"
    export COMPOSE_FILE="$copy/compose.yaml:$work/override.yaml"
    export COMPOSE_ENV_FILES=/dev/null
    cd "$copy"
    # 渡し漏れると、手元の DB の表を作り直してしまう。
    # db-load.sh と同じ指定で見える DB が、ここで起動したものかを見る。
    # 違えば、投入しない
    if ! target="$(docker compose ps --quiet db)" || [ -z "$db" ] || [ "$target" != "$db" ]; then
      echo "投入先が、この確認の DB ではない" >&2
      exit 1
    fi
    TIMEFORMAT=%1R
    status=0
    # || がないと、投入が失敗したときに、時間を書く前に set -e で終わる
    { time scripts/db-load.sh "$2" > "$dir/$1.log" 2>&1 || status=$?; } 2> "$dir/$1.seconds"
    exit "$status"
  ) < /dev/null &
  load=$!
  set +m
  load_status=0
  wait "$load" || load_status=$?
  if [ ! -s "$dir/$1.seconds" ]; then
    die "$1 の投入を始められない (終了コード $load_status)"
  fi
  seconds="$(tail -n 1 "$dir/$1.seconds")"
  echo "| $1 | \`just db-load $2\` | $load_status | $seconds |" >> "$dir/loads.txt"
}

# 成功するはずの投入。失敗したら、続きを確かめられないので終わる
load_ok() {
  run_load "$1" "$2"
  if [ "$load_status" -ne 0 ]; then
    cat "$dir/$1.log" >&2
    die "$1 の投入が失敗した (終了コード $load_status)。出力は $1.log"
  fi
}

# すべての表の「名前 件数 md5 続きの番号」を $1.tables.txt に残す。
# loaded_at は $1.loaded-at.txt に残す
# 表の名前と主キーは、カタログから読む。
# 主キーがない表は、並べる順が決まらないので失敗する
snapshot() {
  local sql
  sql="$(query -c "
    SELECT string_agg(format(
      'SELECT %L AS name, count(*), md5(coalesce(string_agg(%s, E''\n'' ORDER BY %s), '''')), %L FROM public.%I AS t',
      name, CASE name WHEN 'master_meta' THEN 't.version' ELSE 't::text' END, sort_key, next_id, name
    ), ' UNION ALL ') || ' ORDER BY name'
    FROM (
      SELECT c.relname AS name,
        coalesce(
          (SELECT string_agg(format('t.%I', a.attname), ', ' ORDER BY k.position)
            FROM pg_constraint AS p
            CROSS JOIN unnest(p.conkey) WITH ORDINALITY AS k (attnum, position)
            JOIN pg_attribute AS a ON a.attrelid = p.conrelid AND a.attnum = k.attnum
            WHERE p.conrelid = c.oid AND p.contype = 'p'),
          CASE c.relname WHEN 'master_meta' THEN 't.version' ELSE 't.primary_key_not_found' END
        ) AS sort_key,
        coalesce(
          (SELECT string_agg(coalesce(pg_sequence_last_value(s.oid)::text, '-'), ',' ORDER BY s.relname)
            FROM pg_depend AS d JOIN pg_class AS s ON s.oid = d.objid AND s.relkind = 'S'
            WHERE d.classid = 'pg_class'::regclass AND d.refclassid = 'pg_class'::regclass
              AND d.refobjid = c.oid AND d.deptype = 'i'),
          '-'
        ) AS next_id
      FROM pg_class AS c
      WHERE c.relnamespace = 'public'::regnamespace AND c.relkind IN ('r', 'p')
    ) AS tables")"
  if [ -z "$sql" ]; then
    die "$1 の時点で、DB に表がない"
  fi
  query -F ' ' -c "$sql" > "$dir/$1.tables.txt"
  query -c 'SELECT loaded_at FROM master_meta' > "$dir/$1.loaded-at.txt"
}

# 記録 $1 と $2 で違う表の名前を、空白で区切って出す
changed_tables() {
  awk '
    FNR == NR { before[$1] = $0; next }
    { if (!($1 in before) || before[$1] != $0) print $1; seen[$1] = 1 }
    END { for (name in before) if (!(name in seen)) print name }
  ' "$dir/$1.tables.txt" "$dir/$2.tables.txt" | LC_ALL=C sort | paste -s -d ' ' -
}

# 定義のファイルにある表の名前を、空白で区切って出す
defined_tables() {
  sed -n 's/^CREATE TABLE \([a-z0-9_]*\) ($/\1/p' "$@" | LC_ALL=C sort | paste -s -d ' ' -
}

# サーバーが実行中に書き換えない 2 つの表を、名前の一覧 $1 から除く
without_fixed_tables() {
  tr ' ' '\n' <<< "$1" | sed -e '/^ranking_events$/d' -e '/^ranking_initial_scores$/d' | paste -s -d ' ' -
}

# 記録 $2 と $3 で違う表が、$4 とちょうど同じかを確かめる。$1: 確認の名前
check_changed() {
  local changed reason=""
  changed="$(changed_tables "$2" "$3")"
  if [ "$changed" != "$4" ]; then
    reason="違う表が、期待した「${4:-なし}」ではない"
  fi
  record "$1" "$2 と $3 で違う表: ${changed:-なし}" "$reason"
}

# 投入の前の loaded_at $1 と、後の $2 が合わない理由を出す。
# 合っていれば、何も出さない
reload_reason() {
  if [ -z "$1" ] || [ -z "$2" ]; then
    echo "loaded_at を読めない"
    return
  fi
  if [ "$1" = "$2" ]; then
    echo "loaded_at が変わらない"
  fi
}

# 記録 $2 と $3 で、master_meta の loaded_at が違うかを確かめる。$1: 確認の名前
check_reloaded() {
  local before="" after="" reason=""
  # 読めないファイルは空のまま残し、下で不合格にする
  before="$(cat "$dir/$2.loaded-at.txt")" || true
  after="$(cat "$dir/$3.loaded-at.txt")" || true
  reason="$(reload_reason "$before" "$after")"
  record "$1" "${before:-なし} → ${after:-なし}" "$reason"
}

# ユーザーの表をすべて変える (ranking_initial_scores を除く)
# master の投入が通るように、マスターにあるアイテムを、上限までの数で持たせる
dirty_users() {
  query -c "
    UPDATE users SET level = level + 1, access_token_expires_at = '2026-12-01T00:00:00Z' WHERE id <= 100;
    UPDATE wallets SET paid_gems = paid_gems + 1, free_gems = free_gems + 2, coins = coins + 3 WHERE user_id <= 100;
    UPDATE staminas SET current = 0, updated_at = '2026-12-02T00:00:00Z' WHERE user_id <= 100;
    UPDATE login_bonuses SET last_date = '2026-12-02', consecutive_days = 3 WHERE user_id <= 100;
    DELETE FROM inventories WHERE item_uid = (SELECT min(item_uid) FROM inventories WHERE user_id = 1);
    UPDATE inventories SET quantity = quantity - 1 WHERE user_id <= 100 AND quantity > 1;
    INSERT INTO inventories (user_id, item_id, quantity, acquired_at)
      SELECT 1, min(id), 1, '2026-12-02T00:00:00Z' FROM items WHERE max_stack = 1;
    UPDATE presents SET received_at = '2026-12-02T00:00:00Z' WHERE user_id <= 100;
    DELETE FROM quest_progress WHERE user_id <= 100;
    INSERT INTO quest_progress (user_id, quest_id, started_at)
      SELECT 1, max(id), '2026-12-02T00:00:00Z' FROM quests;
    INSERT INTO histories (user_id, type, summary, created_at)
      VALUES (1, 'gacha', 'ガチャ 1 を 1 回引いた', '2026-12-02T00:00:00Z');
    INSERT INTO friend_requests (from_user_id, target_user_id, status, created_at)
      VALUES (2, 3, 'pending', '2026-12-02T00:00:00Z');
    DELETE FROM friendships WHERE user_id = 1 OR friend_user_id = 1;"
}

# 共有の表をすべて変える (ranking_events を除く)。
# 共有の表が初期状態のときだけ動かせる
dirty_shared() {
  query -c "
    UPDATE limited_item_stocks SET reserved_count = 2, sold_count = 1 WHERE limited_item_id = 1;
    INSERT INTO limited_item_reservations (limited_item_id, user_id, reserved_at, purchased_at) VALUES
      (1, 1, '2026-12-02T00:00:00Z', '2026-12-02T00:01:00Z'),
      (1, 2, '2026-12-02T00:00:00Z', NULL);
    UPDATE raids SET current_hp = 0, status = 'defeated', defeated_at = '2026-12-02T00:00:00Z', defeated_by_user_id = 1
      WHERE id = 1;
    INSERT INTO raid_attacks (raid_id, user_id, damage_dealt, attacked_at) VALUES (1, 1, 100, '2026-12-02T00:00:00Z');
    UPDATE guilds SET member_count = 1, shared_coins = shared_coins + 100 WHERE id = 1;
    INSERT INTO guild_members (user_id, guild_id, joined_at) VALUES (1, 1, '2026-12-02T00:00:00Z');
    INSERT INTO rooms (owner_user_id, capacity, member_count, server_address, created_at)
      VALUES (1, 2, 1, '127.0.0.1:7777', '2026-12-02T00:00:00Z');
    INSERT INTO room_members (user_id, room_id, joined_at) SELECT 1, max(id), '2026-12-02T00:00:00Z' FROM rooms;
    UPDATE ranking_scores SET best_score = 999999999
      WHERE (event_id, user_id) = (SELECT event_id, user_id FROM ranking_scores ORDER BY event_id, user_id LIMIT 1);
    INSERT INTO idempotency_keys (user_id, key, endpoint, request_hash, status, created_at)
      VALUES (1, 'verify-db-load', 'POST /verify', repeat('0', 64), 'processing', '2026-12-02T00:00:00Z');
    INSERT INTO receipts (store, receipt, user_id, product_id, granted_paid_gems, verified_at)
      VALUES ('apple', 'gems_120:verify-db-load', 1, 'gems_120', 120, '2026-12-02T00:00:00Z');
    INSERT INTO paid_currency_purchases (user_id, product_id, granted_paid_gems, purchased_at)
      VALUES (1, 'gems_120', 120, '2026-12-02T00:00:00Z');"
}

# 予約と加入の件数と、残りの在庫を、人が読める形で出す
shared_counts() {
  query -c "SELECT format('予約 %s 件、加入 %s 件、残りの在庫 %s',
    (SELECT count(*) FROM limited_item_reservations),
    (SELECT count(*) FROM guild_members),
    (SELECT sum(stock_total - reserved_count) FROM limited_item_stocks))"
}

# 写しのファイル $1 を、sed の式 $2 で書き換える。元の中身は restore で戻す
edit() {
  local saved
  saved="$work/saved.$(basename "$1")"
  cp "$copy/$1" "$saved"
  sed -e "$2" "$saved" > "$copy/$1"
  if cmp -s "$saved" "$copy/$1"; then
    die "写しの $1 を書き換えられない。中身が変わったなら、このスクリプトの書き換え方も直す"
  fi
}

restore() {
  cat "$work/saved.$(basename "$1")" > "$copy/$1"
}

# 投入の終了コードと出力が、期待した失敗と違う理由を出す。
# 期待どおりなら、何も出さない。load_status を使う
# $1: 記録の名前、$2: 出力に含まれるはずの文字列
load_result_reason() {
  if [ "$load_status" -eq 0 ]; then
    echo "投入が成功した"
    return
  fi
  if ! grep --quiet --fixed-strings -- "$2" "$dir/$1.log"; then
    echo "期待した理由 ($2) で失敗していない。出力は $1.log"
  fi
}

# 投入の前後で DB が変わった理由を出す。変わっていなければ、何も出さない
# $1: 記録の名前、$2: 投入の前後で違う表
db_change_reason() {
  if [ -n "$2" ]; then
    echo "DB が変わった"
    return
  fi
  if ! cmp -s "$dir/changed.loaded-at.txt" "$dir/$1.loaded-at.txt"; then
    echo "master_meta の loaded_at が変わった"
  fi
}

# 失敗するはずの投入を行う。
# 期待した理由で失敗して、DB が変わらないことを確かめる
# $1: 記録の名前、$2: 確認の名前、$3: 対象、$4: 出力に含まれるはずの文字列
check_failed_load() {
  local changed reason="" db_reason
  run_load "$1" "$3"
  snapshot "$1"
  changed="$(changed_tables changed "$1")"
  reason="$(load_result_reason "$1" "$4")"
  db_reason="$(db_change_reason "$1" "$changed")"
  if [ -n "$db_reason" ]; then
    reason="${reason:+${reason}、}$db_reason"
  fi
  record "$2" "終了コード ${load_status}、投入の前後で違う表: ${changed:-なし}" "$reason"
  # 変わった DB では、続きの確認の結果に意味がない
  if [ "$load_status" -eq 0 ] || [ -n "$changed" ]; then
    die "$2: 失敗するはずの投入が成功したか、DB が変わったので、続きを確かめない"
  fi
}

# いまの負荷。ほかのコンテナの名前は書かない
machine_load() {
  echo "load average $(sysctl -n vm.loadavg | tr -d '{}' | xargs)、動いているコンテナ $(docker ps --quiet | wc -l | xargs) 個"
}

# 個人の情報 (ホスト名、ユーザー名、IP) は書かない
write_conditions() {
  local changes
  changes="$(git status --porcelain | awk '{ printf "%s%s", (NR > 1 ? "、" : ""), $NF }')"
  cat << EOF
| 項目 | 値 |
| --- | --- |
| 始めた日時 | $started_at |
| 終わった日時 | $(date '+%Y-%m-%d %H:%M:%S %z') |
| コマンド | \`scripts/verify-db-load.sh\` (\`just verify-db-load\`) |
| マシン | $(sysctl -n hw.model)、$(sysctl -n machdep.cpu.brand_string)、$(sysctl -n hw.ncpu) コア |
| OS | $(sw_vers -productName) $(sw_vers -productVersion) |
| Docker | $(docker info --format '{{.OperatingSystem}}')、Engine $(docker version --format '{{.Server.Version}}') |
| Docker の割り当て | CPU $(docker info --format '{{.NCPU}}')、メモリ $(docker info --format '{{.MemTotal}}' | awk '{ printf "%.1f GiB", $1 / 1024 ^ 3 }') |
| Go | $(go env GOVERSION) |
| PostgreSQL | ${postgres_version:-不明} (データは使い捨てのボリューム) |
| 作業ツリーの HEAD | $(git rev-parse HEAD) |
| 作業ツリーの変更 | ${changes:-なし} |
| 始める前の負荷 | ${load_before:-不明} |
| 終わりの負荷 | $(machine_load) |
EOF
}

# 目安を超えたかを書く。$1: 値、$2: 目安
compare_limit() {
  awk -v value="$1" -v limit="$2" \
    'BEGIN { print (value > limit ? "超えた。データを減らす Issue を立てる" : "以内") }'
}

# まとめを書く。$1: 判定。途中で止まったときにも呼ぶので、まだない記録は飛ばす
write_summary() {
  local slowest bytes
  printf '## 判定\n\n%s\n' "$1"
  if [ -s "$dir/failures.txt" ]; then
    echo
    sed 's/^/- /' "$dir/failures.txt"
  fi
  printf '\n## 測った条件\n\n'
  write_conditions
  printf '\n## 確認\n\n| 確認 | 比べた値 | 結果 |\n| --- | --- | --- |\n'
  cat "$dir/checks.txt"
  printf '\n## 投入の時間\n\n'
  echo "SQL の生成から、\`VACUUM (ANALYZE)\` までの時間。1 回目は、Go のコンパイルを含むことがある。"
  printf '\n| 投入 | コマンド | 終了コード | 時間 (秒) |\n| --- | --- | --- | --- |\n'
  cat "$dir/loads.txt"
  slowest="$(awk '$2 ~ /^all-/ && $(NF - 1) > max { max = $(NF - 1) } END { print max }' "$dir/loads.txt")"
  if [ -n "$slowest" ]; then
    printf '\n%s\n' "\`all\` の遅いほうは $slowest 秒で、目安の $max_load_seconds 秒と比べて: $(compare_limit "$slowest" "$max_load_seconds")"
  fi
  if [ -s "$dir/all-1.sizes.txt" ]; then
    printf '\n## 生成した SQL\n\n| ファイル | 大きさ (バイト) | SHA-256 (1 回目) |\n| --- | --- | --- |\n'
    awk 'FNR == NR { hash[$2] = $1; next } { printf "| %s | %s | %s |\n", $2, $1, hash[$2] }' \
      "$dir/all-1.sha256" "$dir/all-1.sizes.txt"
    bytes="$(awk '{ sum += $1 } END { printf "%d", sum }' "$dir/all-1.sizes.txt")"
    printf '\n%s\n' "合計は $bytes バイトで、目安の $max_sql_bytes バイトと比べて: $(compare_limit "$bytes" "$max_sql_bytes")"
  fi
  if [ -s "$dir/all-1.tables.txt" ] && [ -s "$dir/all-2.tables.txt" ]; then
    printf '\n## all を 2 回流したあとの表\n\n'
    echo "続きの番号は、自動で振る番号の最後の値。\`-\` は、番号を振らないか、まだ振っていない。"
    printf '\n| 表 | 件数 | 続きの番号 | 1 回目の md5 | 2 回目の md5 |\n| --- | --- | --- | --- | --- |\n'
    awk 'FNR == NR { md5[$1] = $3; next } { printf "| %s | %s | %s | %s | %s |\n", $1, $2, $4, md5[$1], $3 }' \
      "$dir/all-1.tables.txt" "$dir/all-2.tables.txt"
  fi
  printf '\n## 確かめていないこと\n\n'
  echo "- 本物のサーバーを動かしたままの投入。待つだけのコンテナで代えた"
  echo "- SQL を生成している間にサーバーが起動したときの、投入の直前の 2 回目の確認"
  echo "- 投入を途中で止めたとき"
  echo "- サーバーを止めて master を入れ、起動し直したときに、API が新しいマスターを返すか"
}

# 写しと、作業用のファイルを消す
remove_copy() {
  local path
  if [ -f "$work/files.txt" ]; then
    while read -r path; do
      rm -f "${copy:?}/${path:?}"
    done < "$work/files.txt"
  fi
  # 途中で止めると、生成の一時ファイルも残る
  rm -f "${copy:?}"/db/generated/*.sql "${copy:?}"/db/generated/*.tmp
  rm -f "${work:?}"/saved.* "${work:?}/override.yaml" "${work:?}/files.txt"
  # 空のディレクトリだけを、深い所から消す
  find "${work:?}" -depth -type d -exec rmdir {} \;
  [ ! -e "$work" ]
}

# 片付けの途中で、画面に 1 行出す。出せなくても続ける。
# 出せなかった行は bash に残り、次に書くファイルに混ざる。
# サブシェルで出して、これを防ぐ
show() {
  (echo "$1" 2> /dev/null) || true
}

cleanup() {
  local status=$? pid waited down_status=0
  # 片付けの途中で止められると、残りが消えない。
  # 出力を tee に渡していると、Ctrl-C で tee も終わる。
  # すると、画面に出すだけで SIGPIPE が届くので、これも無視する
  trap '' INT TERM PIPE
  # 止まる前に出せなかった行が、bash に残っていることがある。
  # 次に書くファイルや $() に混ざるので、捨てる
  echo -n > /dev/null

  # 途中で止めたときは、投入がまだ動いている。
  # SQL を生成する Go には送らず、書き終えさせる
  for pid in $(jobs -pr); do
    pkill -TERM -P "$pid" || true
    kill -TERM "$pid" 2> /dev/null || true
    wait "$pid" || true
    # 親が先に終わっても、Go は同じグループに残る。書いている間に写しを消さない
    waited=0
    while kill -0 -- "-$pid" 2> /dev/null && [ "$waited" -lt 60 ]; do
      sleep 1
      waited=$((waited + 1))
    done
  done

  if [ ! -e "$dir/summary.md" ]; then
    # 端末を閉じたときなど、途中で終わっても、終了コードが 0 のことがある
    [ "$status" -ne 0 ] || status=1
    (write_summary "不合格 (途中で終わった。終了コード $status)" > "$dir/summary.md") || true
  fi
  # 出力はファイルに向ける。
  # docker は、画面に書けないと、SIGPIPE を無視していても途中で終わる
  # DOC: https://pkg.go.dev/os/signal#hdr-SIGPIPE
  if [ "$compose_started" = true ]; then
    if [ "$status" -ne 0 ]; then
      compose logs --no-color --no-log-prefix db > "$dir/db.log" 2>&1 || true
    fi
    # docker は INT を自分で受ける。
    # ここで無視しても、もう一度 Ctrl-C を押すと途中で終わる。
    # プロセスのグループを分け、届かせない
    set -m
    compose down --volumes --timeout 0 > "$dir/down.log" 2>&1 < /dev/null &
    set +m
    wait "$!" || down_status=$?
    cat "$dir/down.log" >&2 2> /dev/null || true
    if [ "$down_status" -ne 0 ]; then
      show "片付けに失敗した。$project で始まる名前のコンテナ、ボリューム、ネットワークが残っているかもしれない" >&2
      [ "$status" -ne 0 ] || status=1
    fi
  fi
  if ! remove_copy; then
    show "写しを消せない: $work" >&2
    [ "$status" -ne 0 ] || status=1
  fi
  show "記録: ${dir#"$PWD/"}"
  exit "$status"
}

# 判定を出す
decide_verdict() {
  if [ -s "$dir/failures.txt" ]; then
    echo 不合格
    return
  fi
  echo 合格
}

# 写しを作り、使い捨ての DB を起動する
start_db() {
  load_before="$(machine_load)"
  make_copy
  compose_started=true
  compose up --detach --wait --wait-timeout 120 db
  db="$(compose ps --quiet db)"
  postgres_version="$(query -c 'SHOW server_version')"
}

# 1. all を 2 回続ける
# 初期状態のマスターのバージョンと件数を、続きの確認が比べる。
# 値は initial_version と initial_counts に入れる
verify_repeat() {
  local name expected actual reason
  for name in all-1 all-2; do
    load_ok "$name" all
    snapshot "$name"
    (cd "$copy/db/generated" && shasum -a 256 master.sql shared.sql users.sql) > "$dir/$name.sha256"
    # db-load.sh が渡す loaded_at は秒単位。
    # そのため、次の投入が同じ秒にならないように空ける
    sleep 1
  done
  (cd "$copy/db/generated" && wc -c master.sql shared.sql users.sql) |
    awk '$2 != "total" { print $1, $2 }' > "$dir/all-1.sizes.txt"

  # 読み落とした表があると、違いを見つけられない
  expected="$(defined_tables "$copy"/db/schema/*.sql)"
  actual="$(awk '{ print $1 }' "$dir/all-1.tables.txt" | LC_ALL=C sort | paste -s -d ' ' -)"
  if [ "$actual" != "$expected" ]; then
    die "DB の表が、db/schema/ の定義と違う (DB: ${actual}、定義: $expected)"
  fi
  check_changed "all を 2 回続けると、表が一致する" all-1 all-2 ""
  reason=""
  cmp -s "$dir/all-1.sha256" "$dir/all-2.sha256" || reason="SHA-256 が違う"
  record "all を 2 回続けると、生成した SQL が一致する" "master.sql、shared.sql、users.sql の SHA-256" "$reason"
  check_reloaded "all を 2 回続けると、マスターの投入の日時 (loaded_at) が変わる" all-1 all-2
  initial_version="$(query -c 'SELECT version FROM master_meta')"
  initial_counts="$(shared_counts)"
}

# 2. ユーザーと共有の表を変える。
#    そのあと、失敗する投入で DB が変わらないことを確かめる
# 初期状態のままだと、失敗したはずの投入が確定しても、中身が同じになる。
# それでは見つけられないので、先に変える
# 変えた表の名前と件数を、続きの確認が使う。
# 入れる先は、dirty_user_tables、dirty_shared_tables、dirty_tables、
# changed_counts
verify_failures() {
  local quest_id
  dirty_user_tables="$(without_fixed_tables "$(defined_tables "$copy/db/schema/users.sql")")"
  dirty_shared_tables="$(without_fixed_tables "$(defined_tables "$copy/db/schema/shared.sql")")"
  dirty_tables="$(tr ' ' '\n' <<< "$dirty_user_tables $dirty_shared_tables" | LC_ALL=C sort | paste -s -d ' ' -)"
  dirty_users
  dirty_shared
  snapshot changed
  changed_counts="$(shared_counts)"
  check_changed "準備: ユーザーと共有の表を変える" all-1 changed "$dirty_tables"

  edit db/master/items.csv "\$s/\$/,余分な列/"
  check_failed_load broken-csv "壊れた CSV で失敗し、DB が変わらない" all "列の数が 6 ではない: 7"
  restore db/master/items.csv

  # ranking_scores への写しは、最後の書き込みになる。
  # すべての表を作り直して入れたあとに行うため
  edit db/schema/shared.sql '/chk_ranking_scores_best_score/s/BETWEEN 0 AND 999999999/BETWEEN 0 AND 0/'
  check_failed_load broken-sql "最後の写しの SQL で失敗し、DB が変わらない" all chk_ranking_scores_best_score
  restore db/schema/shared.sql

  # 進行中の人がいるクエスト。CSV の検査は通るように、落ちるアイテムの行も消す
  quest_id="$(query -c 'SELECT max(quest_id) FROM quest_progress')"
  edit db/master/quests.csv "/^$quest_id,/d"
  edit db/master/quest_drops.csv "/^$quest_id,/d"
  check_failed_load missing-quest "進行中のクエストを消したマスターで失敗し、DB が変わらない" master \
    "quest_progress の quest_id が quests にない"
  restore db/master/quests.csv
  restore db/master/quest_drops.csv

  compose up --detach --no-deps --no-recreate server
  check_failed_load server-running "サーバーの起動中は失敗し、DB が変わらない" all "サーバーのコンテナ"
  compose kill server
  # --volumes がないと、イメージの宣言で作られた名前のないボリュームが残る
  compose rm --force --volumes server
}

# 3. master は、共有の表だけを初期状態に戻す。
#    マスターは同じ CSV なので変わらない
verify_master() {
  local counts reason
  load_ok master master
  snapshot master
  check_changed "master のあと、共有の表だけが変わる (ユーザーの通貨と所持品は変わらない)" changed master "$dirty_shared_tables"
  check_changed "master のあと、マスターと共有の表が初期状態に戻る" all-1 master "$dirty_user_tables"
  counts="$(shared_counts)"
  reason=""
  if [ "$counts" != "$initial_counts" ] || [ "$counts" = "$changed_counts" ]; then
    reason="初期状態 ($initial_counts) に戻らない"
  fi
  record "master のあと、予約と加入の記録が消え、在庫が戻る" "前: $changed_counts → 後: $counts" "$reason"
}

# 4. users は、ユーザーと共有の表を初期状態に戻す。
#    ユーザーの表は、2 で変えたまま残っている
verify_users() {
  dirty_shared
  snapshot changed-again
  check_changed "準備: 共有の表をもう一度変える" all-1 changed-again "$dirty_tables"
  load_ok users users
  snapshot users
  check_changed "users のあと、すべての表が、生成した直後の状態に戻る" all-1 users ""
}

# 5. CSV を 1 文字変える
verify_version() {
  local version reason
  edit db/master/items.csv 's/^1001,鉄の剣,/1001,鉄の斧,/'
  load_ok changed-csv master
  snapshot changed-csv
  version="$(query -c 'SELECT version FROM master_meta')"
  reason=""
  if [ "$version" = "$initial_version" ]; then
    reason="バージョンが変わらない"
  fi
  record "CSV を 1 文字変えると、マスターのバージョンが変わる" "$initial_version → $version" "$reason"
  check_changed "CSV を 1 文字変えると、その表とバージョンだけが変わる" all-1 changed-csv "items master_meta"
}

main() {
  local verdict
  if [ "$#" -ne 0 ]; then
    echo "使い方: scripts/verify-db-load.sh" >&2
    exit 1
  fi

  # 実行ごとに変える。
  # 手元の DB や、同時に動かしたほかのテストと重ならないようにする
  project="ghost-node-verify-db-load-$(openssl rand -hex 6)"
  readonly project
  # この実行だけで使い捨てる値。プロセスの一覧に出ないように、環境変数で渡す
  POSTGRES_PASSWORD="$(openssl rand -hex 16)"
  export POSTGRES_PASSWORD

  started_at="$(date '+%Y-%m-%d %H:%M:%S %z')"
  dir="$PWD/tmp/logs/verify-db-load/$(date +%Y%m%d-%H%M%S)"
  mkdir -p "$dir"
  # 1 行も書かないことがあるので、先に作る
  touch "$dir/checks.txt" "$dir/failures.txt" "$dir/loads.txt"
  # Docker から見える場所に置く。
  # .tool-versions は、上のディレクトリのものが使われる
  work="$(mktemp -d "$PWD/tmp/verify-db-load.XXXXXX")"
  copy="$work/repo"
  compose_started=false

  trap cleanup EXIT
  # 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
  trap 'exit 130' INT
  trap 'exit 143' TERM

  start_db
  verify_repeat
  verify_failures
  verify_master
  verify_users
  verify_version

  verdict="$(decide_verdict)"
  write_summary "$verdict" > "$dir/summary.md"
  echo
  cat "$dir/summary.md"
  echo
  if [ "$verdict" != 合格 ]; then
    exit 1
  fi
}

cd "$(dirname "${BASH_SOURCE[0]}")/.."

# source で読むと、確かめずに関数だけを使える
if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  main "$@"
fi
