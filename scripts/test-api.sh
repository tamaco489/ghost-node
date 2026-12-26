#!/usr/bin/env bash
# サーバーをビルドする。
# 使い捨ての PostgreSQL に負荷のときと同じデータを入れて、サーバーを起動する。
# そのあと Schemathesis で、応答が API の定義と合うかを確かめる。
# API の定義は docs/api/*.openapi.yaml。
# 負荷用の API を先に、管理用の API をあとに流す。
# 送るものは定義と tests/api/schemathesis.toml で決まり、毎回同じになる。
# 終わりに、サーバーが SIGTERM で終了コード 0 で終わることを確かめる。
# サニタイザーの報告がないことも確かめる。
# DB とサーバーの設定は tests/scenario/compose.yaml を使う。
# 手元の DB とサーバーには触れない。
# SQL の生成は手元の Go で動き、just db-load と同じ db/generated/ に書く。
# 記録は tmp/logs/test-api/<日時>/ に残す。
#   load.log、admin.log    Schemathesis の出力。
#                          不合格ごとに、同じリクエストを送る curl が出る
#   load.yaml、admin.yaml  送ったリクエストと応答のすべて (VCR の形)
#   load.xml、admin.xml    結果の一覧 (JUnit の形)
#   server.log             サーバーのログ
# エンドポイントを渡すと、それだけを流す。
# 不合格の再現と、直したあとの確認に使う。
# just/local.just の test-api から呼ぶ。
# 使い方: scripts/test-api.sh ["<メソッド> <パス>"]
set -euo pipefail

usage='使い方: scripts/test-api.sh ["<メソッド> <パス>"] (例: "POST /v1/rooms/{room_id}/join")'
if [ "$#" -gt 1 ]; then
  echo "$usage" >&2
  exit 1
fi
endpoint="${1:-}"
case "$endpoint" in
  "") apis=(load admin) ;;
  [A-Z]*" /v1/"*) apis=(load) ;;
  [A-Z]*" /admin/"* | "GET /metrics") apis=(admin) ;;
  *)
    echo "$usage" >&2
    exit 1
    ;;
esac

cd "$(dirname "$0")/.."

# 綴りの誤りを、ビルドとデータの投入の前に見つける。
# 定義の paths の下は、パスが 2 つ、メソッドが 4 つのスペースで始まる。
# 字下げは Prettier の整形で決まる。
if [ -n "$endpoint" ]; then
  definition="docs/api/${apis[0]}.openapi.yaml"
  if ! awk -v path="  ${endpoint#* }:" -v method="    ${endpoint%% *}:" '
    /^[^ ]/ { in_paths = ($0 == "paths:") }
    /^  [^ ]/ { in_path = (in_paths && $0 == path) }
    in_path && /^    [a-z]+:$/ && toupper($0) == method { found = 1 }
    END { exit !found }' "$definition"; then
    echo "$endpoint が $definition にない" >&2
    exit 1
  fi
fi

readonly preset=asan
# 実行ごとに変える。
# 手元のサーバーと DB や、同時に動かしたテストと重ならないようにするため
project="ghost-node-api-$(openssl rand -hex 6)"
network="${project}_default"
log_dir="$PWD/tmp/logs/test-api/$(date +%Y%m%d-%H%M%S)"

export GHOST_SCENARIO_PRESET="$preset"
# この実行だけで使い捨てる値。プロセスの一覧に出ないように、環境変数で渡す
POSTGRES_PASSWORD="$(openssl rand -hex 16)"
export POSTGRES_PASSWORD
export GHOST_API_LOG_DIR="$log_dir"
GHOST_API_USER="$(id -u):$(id -g)"
export GHOST_API_USER

image_id_file="$(mktemp)"
# ビルドのあとに ID に変える。
# それまでは、compose.yaml を読めるようにするだけの値
export GHOST_SCENARIO_IMAGE=ghost-node-toolchain:local

compose() {
  # --env-file: .env を読ませない
  docker compose --env-file /dev/null --project-name "$project" \
    --file tests/scenario/compose.yaml --file tests/api/compose.yaml "$@"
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
    # db-load.sh と同じ指定で見える DB が、ここで起動したものでなければ、
    # 投入しない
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

# API $1 (load か admin) の定義で、ポート $2 のサーバーを確かめる
run_schemathesis() {
  local options=() exit_code=0
  if [ -n "$endpoint" ]; then
    options=(--include-name "$endpoint")
  fi
  echo "$1 の API を確かめる"
  # 裏で動かして wait で待つ。
  # 前で動かすと、終わるまで trap が動かず、途中で止められない。
  # 空の配列を "${options[@]}" で展開すると、macOS の bash では set -u で止まる
  compose run --rm --no-deps -T schemathesis \
    --config-file /tests/schemathesis.toml run "/api/$1.openapi.yaml" \
    --url "http://server:$2" \
    --report-vcr-path "/report/$1.yaml" \
    --report-junit-path "/report/$1.xml" \
    ${options[@]+"${options[@]}"} < /dev/null > "$log_dir/$1.log" 2>&1 &
  wait "$!" || exit_code=$?
  cat "$log_dir/$1.log"
  if [ "$exit_code" -ne 0 ]; then
    fail "$1 の API が、定義と合わないか、照合を終えられない (終了コード $exit_code)"
  fi
}

cleanup() {
  status=$?
  # 片付けの途中で止められると、残りが消えない
  trap '' INT TERM

  # toolchain-run.sh を先に止めると、その中の docker が残る。
  # そのため、docker から止める。
  # SQL を生成する Go には送らず、書き終えさせる
  for pid in $(jobs -pr); do
    pkill -TERM -P "$pid" || true
    kill -TERM "$pid" 2> /dev/null || true
    wait "$pid" || true
  done
  rm -f "$image_id_file"

  if [ "$status" -ne 0 ] && [ "$status" -ne 130 ] && [ "$status" -ne 143 ]; then
    for service in db server; do
      echo "$service のログの終わり:" >&2
      compose logs --no-color --no-log-prefix --tail 100 "$service" >&2 || true
    done
    echo "記録: $log_dir" >&2
  fi

  # 道具と Schemathesis のコンテナは、ネットワークから探す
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

# db/generated は git の対象外なので、取得した直後にはない。
# ないと、DB のコンテナを作れない
mkdir -p db/generated "$log_dir"
# 先に起動し、ビルドの間に初期化と投入を済ませる
compose up --detach db

scripts/toolchain-run.sh --image-id-file "$image_id_file" scripts/build.sh "$preset" &
toolchain=$!
compose up --detach --wait --wait-timeout 60 db
db="$(compose ps --quiet db)"
start_load

wait "$load" || {
  status=$?
  echo "使い捨ての DB への投入に失敗したので、サーバーを起動しない" >&2
  echo "上に just db-load や just db-up の案内があっても、手元の DB 向けなので従わない" >&2
  exit "$status"
}
wait "$toolchain"
GHOST_SCENARIO_IMAGE="$(cat "$image_id_file")"

if ! compose up --detach --wait --wait-timeout 30 server; then
  echo "サーバーが起動の途中で止まったか、30 秒以内に GET /v1/health に 200 を返さない" >&2
  exit 1
fi
server="$(compose ps --all --quiet server)"

# ここからは、失敗しても最後まで確かめ、見つけた誤りをすべて出す
status=0
for api in "${apis[@]}"; do
  case "$api" in
    load) run_schemathesis load 18080 ;;
    admin) run_schemathesis admin 19090 ;;
  esac
done

if [ "$(docker inspect --format '{{.State.Running}}' "$server")" != true ]; then
  fail "サーバーが照合の途中で止まった"
fi
compose stop server
exit_code="$(docker inspect --format '{{.State.ExitCode}}' "$server")"
if [ "$exit_code" != 0 ]; then
  fail "サーバーの終了コードが 0 ではない: $exit_code"
fi
compose logs --no-color --no-log-prefix server > "$log_dir/server.log"
# 処理を打ち切って終わると、報告があっても終了コードが 0 になることがある
if grep --quiet --extended-regexp 'Sanitizer|: runtime error: ' "$log_dir/server.log"; then
  fail "サーバーのログに、サニタイザーの報告がある"
fi

echo "記録: $log_dir"
if [ "$status" -ne 0 ]; then
  exit "$status"
fi
