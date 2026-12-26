#!/usr/bin/env bash
# 使い捨ての PostgreSQL とサーバーを起動し、シナリオテストを動かす。
# サーバーとテストは、先にビルドする。
# DB には、負荷のときと同じデータを入れる。
# テストは、同じネットワークのコンテナで動かす。
# 続けて、同じサーバーに、順番を並べ替えたテストをもう一度送る。
# 順番に頼るテストを見つけるため。
# そのあと、サーバーと DB の起動と停止の順番に関わる動きを確かめる。
# 順番は次のとおり。
#   1. 限定アイテムを変えてから、サーバーを起動し直す。
#      変えた値は残り、POST /admin/reset で初期値に戻る。
#      冪等性キーの記録は、処理中のものだけが消え、そのキーでガチャを引ける
#   2. DB を止める。サーバーは動き続ける。
#      次の API は、500 と internal_error の本文を返す。
#        DB を使うユーザー、通貨、スタミナ、履歴、所持品の API
#        障害を注入できないトークンの更新
#        DB を使う管理用の API
#      DB を使わない API は、200 を返し続ける。
#      GET /v1/health と、アイテムのマスターの 1 件などが当たる
#   3. サーバーを SIGTERM で止める。
#      終了コード 0 で終わり、ログにサニタイザーの報告がない
#   4. DB が止まったまま、サーバーを起動する。
#      理由を出して 0 以外で終わる
#   5. データを入れていない DB で、サーバーを起動する。
#      just db-load all を案内して 0 以外で終わる
# SQL の生成は手元の Go で動き、just db-load と同じ db/generated/ に書く。
# 失敗したら、サーバーと PostgreSQL のログを出す。
# 成功でも失敗でも、終わったら、作ったコンテナとネットワークを消す。
# ここで作ったもの以外は消さない。
# just/local.just の test-scenario と test-scenario-tsan から呼ぶ。
# 使い方: scripts/test-scenario.sh <プリセット>
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "使い方: scripts/test-scenario.sh <プリセット>" >&2
  exit 1
fi

cd "$(dirname "$0")/.."

# 実行ごとに変え、ほかのサーバーと DB に重ならないようにする。
# 手元のものと、同時に動かしたテストのものが当たる
project="ghost-node-scenario-$(openssl rand -hex 6)"
# Compose が作るネットワークの名前
network="${project}_default"

export GHOST_SCENARIO_PRESET="$1"
# この実行だけで使い捨てる値。プロセスの一覧に出ないように、環境変数で渡す
POSTGRES_PASSWORD="$(openssl rand -hex 16)"
export POSTGRES_PASSWORD
export GHOST_SCENARIO_HOST=server
readonly load_port=18080
readonly admin_port=19090
export GHOST_SCENARIO_LOAD_PORT="$load_port"
export GHOST_SCENARIO_ADMIN_PORT="$admin_port"
# テストが DB の値を確かめるための接続先。
# tests/scenario/compose.yaml の server と同じにする
export GHOST_SCENARIO_DB_HOST=db
export GHOST_SCENARIO_DB_USER=ghost_node
export GHOST_SCENARIO_DB_PASSWORD="$POSTGRES_PASSWORD"
export GHOST_SCENARIO_DB_NAME=ghost_node

# 道具のイメージの ID を、toolchain-run.sh が書き出す
image_id_file="$(mktemp)"
# ビルドのあとに ID に変える。
# それまでは、compose.yaml を読めるようにするだけの値
export GHOST_SCENARIO_IMAGE=ghost-node-toolchain:local

compose() {
  # --env-file: .env を読ませない
  docker compose --env-file /dev/null --project-name "$project" \
    --file tests/scenario/compose.yaml "$@"
}

# 道具のコンテナを裏で動かす。
# 続けて wait で待つ。
# 前で動かすと、終わるまで trap が動かず、途中で止められない。
# 起動待ちと停止では、compose を前で動かす。
# その間にスクリプトだけに届いた SIGTERM は、compose が終わるまで効かない
start_toolchain() {
  scripts/toolchain-run.sh --network "$network" \
    --image-id-file "$image_id_file" \
    --env GHOST_SCENARIO_HOST \
    --env GHOST_SCENARIO_LOAD_PORT \
    --env GHOST_SCENARIO_ADMIN_PORT \
    --env GHOST_SCENARIO_DB_HOST \
    --env GHOST_SCENARIO_DB_USER \
    --env GHOST_SCENARIO_DB_PASSWORD \
    --env GHOST_SCENARIO_DB_NAME \
    "$@" &
  toolchain=$!
}

# 使い捨ての DB にデータを入れる。裏で動かし、続けて wait で待つ
start_load() {
  # プロセスのグループを分け、Ctrl-C を直接届かせない。
  # SQL を生成する Go が途中で止まると、db/generated/ に一時ファイルが残る。
  # 止めるのは cleanup が行う
  set -m
  (
    # db-load.sh は、Compose のプロジェクトとファイルを環境変数から受け取る
    export COMPOSE_PROJECT_NAME="$project"
    export COMPOSE_FILE=tests/scenario/compose.yaml
    export COMPOSE_ENV_FILES=/dev/null
    # 渡し漏れると、手元の DB の表を作り直してしまう。
    # db-load.sh と同じ指定で見える DB が、ここで起動したものかを確かめる。
    # 違えば、投入しない
    if ! target="$(docker compose ps --quiet db)" || [ -z "$db" ] || [ "$target" != "$db" ]; then
      echo "投入先が、このテストの DB ではない" >&2
      exit 1
    fi
    exec scripts/db-load.sh all
  ) &
  load=$!
  set +m
}

# 見つけた誤りを出して、続ける。先に失敗していたら、その終了コードを残す
fail() {
  echo "$1" >&2
  [ "$status" -ne 0 ] || status=1
}

# 報告があっても、終了コードが 0 になることがある。
# サーバーが処理を打ち切って終わったときに起きる
check_sanitizer() {
  if grep --quiet --extended-regexp 'Sanitizer|: runtime error: ' <<< "$1"; then
    fail "サーバーのログに、サニタイザーの報告がある"
  fi
}

# 動いているサーバーに、パス $1 の GET をコンテナの中から送る。
# ステータス $2 を返すかを確かめる。
# 認証の要らないパスにも、同じトークンを送る。
# ポートを開いていないので、ホストからは送れない。
# マスターの一覧のように、本文が長い API にも送る。
# そのため、check_response と違い、最初の行だけを読む
check_status_without_db() {
  local line
  # shellcheck disable=SC2016 # $1 は、コンテナの中の bash が展開する
  line="$(compose exec -T server timeout 5 bash -c '
    exec 3<>/dev/tcp/127.0.0.1/18080 &&
      printf "GET %s HTTP/1.1\r\nHost: localhost\r\nAuthorization: Bearer user-123\r\nConnection: close\r\n\r\n" "$1" >&3 &&
      head -n 1 <&3
  ' bash "$1" | tr -d '\r')" || true
  echo "DB を止めたあとの GET $1: ${line:-応答なし}"
  if [[ "$line" != "HTTP/1.1 $2 "* ]]; then
    fail "DB を止めたあとの GET $1 が $2 を返さない: ${line:-応答なし}"
  fi
}

# 動いているサーバーに、コンテナの中から送り、ステータスを確かめる。
# 応答の本文を response_body に入れる。
# $1: ポート
# $2: メソッドとパス
# $3: 本文。ASCII だけにする
# $4: 返すはずのステータス
# $5: 足すヘッダー。行ごとに \r\n で終える。省ける
check_response() {
  local response line
  # shellcheck disable=SC2016 # $1〜$4 は、コンテナの中の bash が展開する
  response="$(compose exec -T server timeout 10 bash -c '
    exec 3<>"/dev/tcp/127.0.0.1/$1" &&
      printf "%s HTTP/1.1\r\nHost: localhost\r\n%sContent-Length: %d\r\nConnection: close\r\n\r\n%s" "$2" "$4" "${#3}" "$3" >&3 &&
      cat <&3
  ' bash "$1" "$2" "$3" "${5:-}" | tr -d '\r')" || true
  line="${response%%$'\n'*}"
  # ヘッダーのあとの空行より後ろ。
  # $() が末尾の改行を消すので、本文がなければ空行もない
  response_body=""
  if [[ "$response" == *$'\n\n'* ]]; then
    response_body="${response#*$'\n\n'}"
  fi
  echo "$2 $3: ${line:-応答なし} $response_body"
  if [[ "$line" != "HTTP/1.1 $4 "* ]]; then
    fail "$2 が $4 を返さない: ${line:-応答なし}"
  fi
}

# DB を止めたサーバーが、500 と internal_error の本文を返すかを確かめる。
# 認証の要らない API にも、同じトークンを送る。
# $1: ポート
# $2: メソッドとパス
# $3: 本文。省ける
check_internal_error_without_db() {
  check_response "$1" "$2" "${3:-}" 500 $'Authorization: Bearer user-123\r\n'
  if [ "$response_body" != '{"error":{"code":"internal_error","message":"internal server error"}}' ]; then
    fail "DB を止めたあとの $2 が internal_error の本文を返さない: ${response_body:-本文なし}"
  fi
}

# 使い捨ての DB に SQL $1 を流し、結果の値だけを出す
query_db() {
  compose exec -T db psql --no-psqlrc --quiet -At -v ON_ERROR_STOP=1 \
    -h 127.0.0.1 -U ghost_node -d ghost_node -c "$1" < /dev/null
}

# サーバーを SIGTERM で止め、終了コードが 0 かを確かめる
stop_server() {
  local exit_code
  compose stop server
  exit_code="$(docker inspect --format '{{.State.ExitCode}}' "$server")"
  echo "サーバーの終了コード: $exit_code"
  if [ "$exit_code" != 0 ]; then
    fail "サーバーの終了コードが 0 ではない: $exit_code"
  fi
}

# 終わったサーバーが、理由を出して 0 以外で終わったかを確かめる。
# $1 から $3 は check_start_failure と同じ。
# $4: サーバーのログ
check_exit_reason() {
  local exit_code
  exit_code="$(docker inspect --format '{{.State.ExitCode}}' "$1")"
  echo "$2サーバーの終了コード: $exit_code"
  if [ "$exit_code" = 0 ]; then
    fail "$2サーバーの終了コードが 0 になった"
  fi
  if ! grep --quiet --fixed-strings -- "$3" < <(grep '^サーバーを始められない: .' <<< "$4"); then
    fail "$2サーバーが、始められない理由を出さない: $3"
  fi
}

# サーバーをもう 1 つ起動し、始められずに終わるかを確かめる。
# 30 秒以内に、理由を出して 0 以外で終わらなければ、失敗にする。
# $1: コンテナの名前
# $2: 出力に使う、起動のしかたの説明
# $3: 理由に含まれる文字列
check_start_failure() {
  local running log
  local deadline=$((SECONDS + 30))
  # --no-deps: 付けないと、Compose が DB を起動する
  compose run --detach --no-deps --name "$1" server > /dev/null
  while running="$(docker inspect --format '{{.State.Running}}' "$1")" &&
    [ "$running" = true ] && [ "$SECONDS" -lt "$deadline" ]; do
    sleep 0.2
  done
  log="$(docker logs "$1" 2>&1)"
  echo "$2サーバーのログ:"
  echo "$log"
  if [ "$running" != false ]; then
    fail "$2サーバーが、30 秒以内に終わらない"
  fi
  if [ "$running" = false ]; then
    check_exit_reason "$1" "$2" "$3" "$log"
  fi
  check_sanitizer "$log"
}

# 1. 変えた在庫は再起動しても残り、初期化で戻る。
# メモリーに覚えた初期値で戻すと、再起動のあとに、変えた値を初期値とみなす。
# 時刻や遅延も、再起動で既定に戻る
check_restart() {
  local item initial changed draw draw_hash keys
  item="PUT /admin/limited-items/1"
  check_response "$admin_port" "POST /admin/reset" "" 204
  check_response "$admin_port" "$item" '{}' 200
  initial="$response_body"
  check_response "$admin_port" "$item" '{"stock_total":7,"price_paid_gems":1,"sale_starts_at":"2001-01-01T00:00:00Z","sale_ends_at":"2002-01-01T00:00:00Z"}' 200
  changed="$response_body"
  if [ "$changed" = "$initial" ]; then
    fail "限定アイテムの値が変わらない"
  fi
  # 途中で落ちたサーバーが残した記録の代わりに、処理中の記録を直接入れる。
  # 初期化したので、ほかの記録はない。
  # 処理中の記録は、あとで送るリクエストのものにする
  draw='{"count":1}'
  draw_hash="$(printf 'POST\n/v1/gacha/1/draws\n%s' "$draw" | openssl dgst -sha256 -r | cut -c 1-64)"
  if ! query_db "INSERT INTO idempotency_keys (user_id, key, endpoint, request_hash, status, response_status, response_body, created_at)
    VALUES (1, 'completed', 'POST /', repeat('0', 64), 'completed', 200, '{}', '2026-01-01T00:00:00Z'),
      (1, 'processing', 'POST /v1/gacha/{gacha_id}/draws', '$draw_hash', 'processing', NULL, NULL, '2026-01-01T00:00:00Z')"; then
    fail "冪等性キーの記録を入れられない"
  fi
  stop_server
  # 同じコンテナを start で起動する。
  # up は、イメージの ID が変わっていると、コンテナを作り直す
  if ! compose start --wait --wait-timeout 30 server; then
    fail "サーバーを起動し直せない"
  fi
  check_response "$admin_port" "$item" '{}' 200
  if [ "$response_body" != "$changed" ]; then
    fail "再起動すると、変えた限定アイテムの値が残らない"
  fi
  keys="$(query_db "SELECT string_agg(key, ',' ORDER BY key) FROM idempotency_keys")" || true
  echo "再起動のあとに残った冪等性キーの記録: ${keys:-なし}"
  if [ "$keys" != completed ]; then
    fail "再起動で、処理中の冪等性キーの記録だけが消えない: ${keys:-なし}"
  fi
  # 処理中だったキーでも、送り直せる
  check_response "$admin_port" "PUT /admin/users/1" '{"wallet":{"free_gems":300}}' 200
  check_response "$load_port" "POST /v1/gacha/1/draws" "$draw" 200 $'Authorization: Bearer user-1\r\nIdempotency-Key: processing\r\n'
  check_response "$admin_port" "POST /admin/reset" "" 204
  check_response "$admin_port" "$item" '{}' 200
  if [ "$response_body" != "$initial" ]; then
    fail "再起動のあとの初期化で、限定アイテムが初期値に戻らない"
  fi
}

# 2. DB が止まっても、サーバーは動き続ける
check_without_db() {
  compose stop db
  check_internal_error_without_db "$load_port" "GET /v1/users/me"
  check_internal_error_without_db "$load_port" "GET /v1/users/me/wallet"
  check_internal_error_without_db "$load_port" "GET /v1/users/me/stamina"
  check_internal_error_without_db "$load_port" "GET /v1/users/me/histories"
  check_internal_error_without_db "$load_port" "GET /v1/users/me/inventory"
  check_internal_error_without_db "$load_port" "DELETE /v1/users/me/inventory/1"
  check_internal_error_without_db "$load_port" "POST /v1/auth/token/refresh" '{"refresh_token":"refresh-123"}'
  check_internal_error_without_db "$admin_port" "GET /admin/tokens"
  check_internal_error_without_db "$admin_port" "PUT /admin/users/1" '{}'
  check_internal_error_without_db "$admin_port" "PUT /admin/limited-items/1" '{}'
  check_internal_error_without_db "$admin_port" "PUT /admin/raids/1" '{"max_hp":1,"current_hp":1}'
  check_internal_error_without_db "$admin_port" "POST /admin/reset"
  check_status_without_db /v1/health 200
  check_status_without_db /v1/master/items/1001 200
  check_status_without_db /v1/master/version 200
  check_status_without_db /v1/master/items 200
  check_status_without_db /v1/master/quests 200
  check_status_without_db /v1/notices 200
  check_status_without_db /v1/events 200
}

# 3. SIGTERM で止める。
# DB は止まっている。
# DB が動いているときの停止は、server-check.sh が確かめる
check_stop() {
  local log
  stop_server
  # 引数の中で動かすと、失敗しても止まらない
  log="$(compose logs --no-color --no-log-prefix server)"
  check_sanitizer "$log"
}

# 4. DB が止まったまま起動する
check_start_without_db() {
  # イメージの ID を読み直す。
  # ctest の前にもビルドしている。
  # イメージの保存方式によっては、同じ中身でも ID が変わる。
  # 前の ID のイメージは消える
  GHOST_SCENARIO_IMAGE="$(cat "$image_id_file")"
  check_start_failure "$project-without-db" "DB が止まったまま起動した" "に接続できない"
}

# 5. データを入れていない DB で起動する。
# DB のデータはメモリーに置いているので、止めたときに消えている。
# 起動し直すと、表のない DB になる
check_start_without_data() {
  compose up --detach --wait --wait-timeout 60 db
  check_start_failure "$project-without-data" "データを入れていない DB で起動した" "just db-load all"
}

cleanup() {
  status=$?
  # 片付けの途中で止められると、残りが消えない
  trap '' INT TERM

  # 途中で止めたときは、道具のコンテナがまだ動いている。
  # docker から止める。
  # toolchain-run.sh を先に止めると、その中の docker が残る。
  # SQL を生成する Go には送らず、書き終えさせる
  for pid in $(jobs -pr); do
    pkill -TERM -P "$pid" || true
    kill -TERM "$pid" 2> /dev/null || true
    wait "$pid" || true
  done
  # 書き込む toolchain-run.sh が止まってから消す
  rm -f "$image_id_file"

  # 途中で止めたときは出さない。サーバーのログは、埋もれないように最後に出す
  if [ "$status" -ne 0 ] && [ "$status" -ne 130 ] && [ "$status" -ne 143 ]; then
    for service in db server; do
      echo "$service のログ:" >&2
      compose logs --no-color --no-log-prefix "$service" >&2 || true
    done
  fi

  # 道具のコンテナは Compose の管理の外なので、ネットワークから探す
  if containers="$(docker ps --all --quiet --filter "network=$network")"; then
    for id in $containers; do
      docker rm --force "$id" > /dev/null || true
    done
  fi
  if ! compose down --volumes --timeout 0; then
    echo "片付けに失敗した。$project で始まる名前のコンテナとネットワークが残っているかもしれない" >&2
    [ "$status" -ne 0 ] || status=1
  fi
  exit "$status"
}
trap cleanup EXIT
# 書かないと、Ctrl-C で止めたときに、終了コードが 0 になることがある
trap 'exit 130' INT
trap 'exit 143' TERM

# git の対象外なので、取得した直後にはない。ないと、DB のコンテナを作れない
mkdir -p db/generated
# 先に起動し、ビルドの間に初期化と投入を済ませる。
# 道具のコンテナがつなぐネットワークもここで作る
compose up --detach db

start_toolchain scripts/build.sh "$1"
compose up --detach --wait --wait-timeout 60 db
db="$(compose ps --quiet db)"
start_load

# 投入のほうが早く終わるので、先に待つ
wait "$load" || {
  status=$?
  echo "使い捨ての DB への投入に失敗したので、サーバーを起動しない" >&2
  echo "上に just db-load や just db-up の案内があっても、手元の DB 向けなので従わない。原因を直して、このテストをもう一度実行する" >&2
  exit "$status"
}
wait "$toolchain"
GHOST_SCENARIO_IMAGE="$(cat "$image_id_file")"

if ! compose up --detach --wait --wait-timeout 30 server; then
  echo "サーバーが起動の途中で止まったか、30 秒以内に GET /v1/health に 200 を返さない" >&2
  exit 1
fi
server="$(compose ps --all --quiet server)"

start_toolchain ctest --preset "$1" -L scenario
status=0
wait "$toolchain" || status=$?

# ここからは、失敗しても最後まで確かめ、見つけた誤りをすべて出す

# ctest は 1 件ごとに別のプロセスで動かすので、--gtest_shuffle が効かない。
# 実行ファイルを直接動かし、すべてを 1 つのプロセスで、毎回違う順に動かす。
# 失敗した順は、出力の seed を --gtest_random_seed に渡すと再現できる。
# ctest と違って時間の上限がないので、timeout で付ける
start_toolchain timeout 300 "build/$1/tests/scenario/ghost_scenario_test" --gtest_shuffle
wait "$toolchain" || fail "シナリオテストの順番を並べ替えると失敗する"

running="$(docker inspect --format '{{.State.Running}}' "$server")"
if [ "$running" != true ]; then
  fail "サーバーがテストの途中で止まった"
fi

# 前の確認が残した状態から始めるので、順番を変えない
check_restart
check_without_db
check_stop
check_start_without_db
check_start_without_data

if [ "$status" -ne 0 ]; then
  exit "$status"
fi
